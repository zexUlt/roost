// The check of the geometry of a window (tests/helpers/layout_check.hpp) on the
// surfaces that the pilot (layout_check_test) does not look at: the About
// window, the dialogs and the popups, each opened in the window that hosts it
// and checked at the widths of that window (a dialog lives in the overlay of
// its window and is bounded by it), the command palette, the lists of the
// combo boxes, and the page of a plugin in the settings window.
//
// The window, the daemon and the plugins are the real ones
// (helpers/sessions_window.hpp). Every surface is opened the way the case that
// already opens it does, named at the case; where that way needs a machine of
// its own (a daemon that refuses the window, a plugin that waits for a
// restart), the real object of the window is asked its question directly, and
// the case says so.
//
// With ROOST_TEST_SNAPSHOTS set to a directory, a picture of every width that
// has problems is saved there.

#include <QAbstractItemModel>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQmlExtensionPlugin>
#include <QQuickItem>
#include <QQuickWindow>
#include <QSaveFile>
#include <QTest>

#include <algorithm>
#include <cmath>
#include <functional>
#include <memory>
#include <optional>

#include "helpers/combo_popup.hpp"
#include "helpers/layout_check.hpp"
#include "helpers/scoped_env.hpp"
#include "helpers/sessions_window.hpp"
#include "helpers/snapshot.hpp"
#include "qml_api/bottom_panel.hpp"
#include "roost/bottom_panels.hpp"
#include "roost/settings_pages.hpp"
#include "roost/status_items.hpp"

using namespace roost;
using namespace roost::testing;

Q_IMPORT_QML_PLUGIN(Roost_ApiPlugin)
Q_IMPORT_QML_PLUGIN(Roost_ShellPlugin)

namespace {

// A fake `claude` that lists the sessions of the fixture in directories that
// exist (the form of a new session starts in the directory of the session
// under the cursor) and refuses to start one with no terminal, as the real one
// does in a directory it does not trust (the case of sessions_trust_test).
constexpr const char* REFUSING_CLAUDE = R"sh(#!/bin/sh
dir=$(dirname "$0")
verb=$1
if [ "$verb" = --bg ]; then verb=bg; fi
case "$verb" in
agents)
  d="$dir/work/a-directory-with-a-long-name"
  mkdir -p "$d/alpha" "$d/beta" "$d/gamma" "$d/delta"
  sed 's|"/work/|"'"$dir"'/work/a-directory-with-a-long-name/|g' "$dir/agents.json"
  ;;
attach)
  cd / && FAKE_TUI_GREETING=$2 exec "$dir/fake_tui"
  ;;
bg)
  echo 'Workspace not trusted. Run `claude` in /x once and accept the trust prompt, then retry.' >&2
  exit 1
  ;;
*) exit 2 ;;
esac
)sh";

// A title that no row of a list is wide enough for: the heading of the question
// of the sessions panel has it.
const QString LONG_TITLE = QString(
                               "Rework the whole layout of the settings "
                               "window and its dialogs ")
                               .repeated(3)
                               .trimmed();

QQuickItem* InItems(QQuickItem* item, const QString& name) {
    if (item->objectName() == name) {
        return item;
    }
    for (QQuickItem* const child : item->childItems()) {
        if (QQuickItem* const found = InItems(child, name)) {
            return found;
        }
    }
    return nullptr;
}

// The item of a window by objectName, in the tree of the content and in the
// overlay under it, where the popups hang.
QQuickItem* Named(QQuickWindow* window, const QString& name) {
    return InItems(window->contentItem(), name);
}

// The item that holds the parts of a popup (its card, header, content and
// footer): the parent of its content.
QQuickItem* ItemOf(QObject* popup) {
    auto* const content = popup->property("contentItem").value<QQuickItem*>();
    return content != nullptr ? content->parentItem() : nullptr;
}

bool HasProblem(const QList<LayoutProblem>& problems, const QString& kind,
                const QString& name) {
    return std::ranges::any_of(problems, [&](const LayoutProblem& problem) {
        return problem.Kind == kind && problem.Concerns(name);
    });
}

// A defect that is tracked, as the case that has it names it: the test that
// tells a problem that is it (and nothing else), and why it is expected. A case
// passes a Defect only when the defect is expected on the platform and at the
// width of the build (a font or a key that differs); with none, every problem
// fails the case. `ByDesign` tells the problems that are the design of the
// surface (an elision it documents): they are let through, and nothing is
// expected of them.
struct Defect {
    std::function<bool(const LayoutProblem&)> Matches = {};
    const char* Why = "";
    std::function<bool(const LayoutProblem&)> ByDesign = {};
};

}  // namespace

class LayoutCheckDialogsTest : public SessionsWindow {
    Q_OBJECT

private:
    // The window against the real daemon, with the plugins; the logs and the
    // settings of the case are in its directory, never the user's.
    void BootWindow(const char* claude = FAKE_CLAUDE,
                    const std::function<bool()>& beforeStart = {}) {
        Socket_.emplace("ROOST_SOCKET", SocketPath().toUtf8());
        Config_.emplace("ROOST_CONFIG", Dir_->filePath("config").toUtf8());
        Boot(4, claude, false, beforeStart);
        if (QTest::currentTestFailed()) {
            return;
        }
        Window()->setObjectName("main");
        // As main() makes them, next to the shell: the pages of the plugins
        // for the settings window and the bottom panels (the log).
        auto* const settings =
            Root()->findChild<QQuickWindow*>("settingsWindow");
        QVERIFY(settings != nullptr);
        settings->setProperty("opensFiles", false);
        Pages_ = std::make_unique<SettingsPages>(*settings, *Loader_);
        // The status items give logs.togglePanel its handler.
        Items_ = std::make_unique<StatusItems>(*Root(), *Loader_);
        Bottom_ = std::make_unique<BottomPanels>(
            *Root(), *Loader_, *Singleton_->bottomPanel(), *Api_);
    }

    // The settings window, shown, on a page: {"category": key} or
    // {"plugin": id} (the way layout_check_test opens it).
    QQuickWindow* OpenSettings(const QVariantMap& target) {
        QMetaObject::invokeMethod(Root(), "openSettings",
                                  Q_ARG(QVariant, QVariant(target)));
        auto* const window = Root()->findChild<QQuickWindow*>("settingsWindow");
        if (window == nullptr) {
            return nullptr;
        }
        window->setProperty("opensUrls", false);
        if (!QTest::qWaitForWindowExposed(window, TIMEOUT_MS)) {
            return nullptr;
        }
        return window;
    }

    // The popup of the host window with the name (a popup is no item).
    QObject* PopupOf(QQuickWindow* host, const QString& name) {
        for (QObject* const found : Root()->findChildren<QObject*>(name)) {
            const auto* const anchor =
                found->property("parent").value<QQuickItem*>();
            if (anchor != nullptr && anchor->window() == host) {
                return found;
            }
        }
        return nullptr;
    }

    // Waits until the popup is open, with its enter transition done.
    bool IsOpen(QObject* popup) {
        return QTest::qWaitFor(
            [&] {
                return popup->property("opened").toBool() &&
                       ItemOf(popup) != nullptr && ItemOf(popup)->width() > 0;
            },
            TIMEOUT_MS);
    }

    // The problems of the popup's own content at the widths of the host: the
    // popup is open, and what the host shows around it is not looked at. The
    // layout is waited for first (what the case changed just before). `name`
    // is how the lines and the pictures call the popup (its objectName and
    // `Item`, unless it is given); the tree keeps its names.
    QList<LayoutProblem> PopupProblems(QQuickWindow* host, QObject* popup,
                                       const QStringList& allow = {},
                                       const QString& name = {}) {
        const QString shown =
            (name.isEmpty() ? popup->objectName() : name) + "Item";
        QQuickItem* const item = ItemOf(popup);
        if (item == nullptr) {
            return {{.Kind = "sweep",
                     .Names = {},
                     .Window = {},
                     .Line = shown + " has no content"}};
        }
        if (!WaitForLayout(host)) {
            return {{.Kind = "sweep",
                     .Names = {},
                     .Window = {},
                     .Line = shown + ": the layout did not settle"}};
        }
        // The main window has a least height, and what is judged of its
        // dialogs there (#690) depends on it having been swept.
        return SweepProblems(host, allow, {}, item, shown,
                             {.NeedLeastHeight = host == Window()});
    }

    // What a sweep found: a size that was not reached fails; the problems of
    // each defect that is expected (if any is given) are taken out and expected
    // to fail; anything else fails, the problems of a defect that is not
    // expected here too.
    static void Judge(QList<LayoutProblem> problems,
                      const QList<Defect>& defects = {}) {
        const QList<LayoutProblem> failures = TakeSweepFailures(problems);
        QVERIFY2(failures.isEmpty(), qPrintable(Lines(failures)));
        for (const Defect& defect : defects) {
            if (defect.ByDesign) {
                TakeIf(problems, defect.ByDesign);
            }
        }
        QList<QList<LayoutProblem>> known;
        for (const Defect& defect : defects) {
            known.append(defect.Matches ? TakeIf(problems, defect.Matches)
                                        : QList<LayoutProblem>());
        }
        QVERIFY2(problems.isEmpty(), qPrintable(Lines(problems)));
        for (qsizetype i = 0; i < defects.size(); ++i) {
            if (defects[i].Matches) {
                QEXPECT_FAIL("", defects[i].Why, Continue);
                QVERIFY2(known[i].isEmpty(), qPrintable(Lines(known[i])));
            }
        }
    }

    static void Judge(QList<LayoutProblem> problems, const Defect& defect) {
        Judge(std::move(problems), QList<Defect>{defect});
    }

    // #690: a dialog has a fixed size, and at the least width of the main
    // window it is cut off by the window, where it is wider than that; at the
    // least height of the window it is cut off in the same way, where it is
    // taller. Given only when the dialog is wider or
    // taller than the least size. A problem is the defect when it is
    //  - `outside`;
    //  - of an item within the box of the dialog (its popupItem), so the item
    //    is not where it is for what it does but for where the dialog is; on a
    //    side where the window cuts it at the top or the bottom it may be
    //    beyond the box too: a dialog is kept to the height of the window, and
    //    what does not fit is below it;
    //  - cut by an edge of the window, and by nothing else: it goes beyond the
    //    left or the right edge, at the least width and with the dialog wider
    //    than that, or beyond the top or the bottom edge, at the least height
    //    and with the dialog taller than that (the limit it breaks on that
    //    side is the edge of the window itself, not a clip inside the dialog),
    //    and on every other side it is within what is shown.
    // An item that is outside the box of the dialog, or cut by a clip of its
    // own, or by an edge that the dialog does not have to be cut by, is not the
    // defect and fails the case.
    static Defect FixedSize(QQuickWindow* host, QObject* dialog) {
        const int least = host->minimumWidth();
        const int lowest = host->minimumHeight();
        const bool wide = dialog->property("width").toInt() > least;
        const bool tall =
            lowest > 0 && dialog->property("height").toInt() > lowest;
        if (!wide && !tall) {
            return {};
        }
        const char* why =
            wide && tall
                ? "#690: the dialog is wider than the window at its least "
                  "width and taller than it at its least height"
            : wide ? "#690: the dialog is wider than the window at its least "
                     "width"
                   : "#690: the dialog is taller than the window at its least "
                     "height";
        return {
            .Matches =
                [wide, tall, least, lowest](const LayoutProblem& problem) {
                    constexpr double tolerance = 0.5;
                    const QRectF& box = problem.Box;
                    const QRectF& shown = problem.Shown;
                    const QRectF& card = problem.Scope;
                    const bool cutRight =
                        wide && problem.Width == least &&
                        box.right() > shown.right() + tolerance &&
                        std::abs(shown.right() - problem.Width) <= tolerance;
                    const bool cutLeft =
                        wide && problem.Width == least &&
                        box.left() < shown.left() - tolerance &&
                        std::abs(shown.left()) <= tolerance;
                    const bool cutBottom =
                        tall && problem.Height == lowest &&
                        box.bottom() > shown.bottom() + tolerance &&
                        std::abs(shown.bottom() - problem.Height) <= tolerance;
                    const bool cutTop = tall && problem.Height == lowest &&
                                        box.top() < shown.top() - tolerance &&
                                        std::abs(shown.top()) <= tolerance;
                    return problem.Kind == "outside" &&
                           box.left() >= card.left() - tolerance &&
                           box.right() <= card.right() + tolerance &&
                           (cutTop || box.top() >= card.top() - tolerance) &&
                           (cutBottom ||
                            box.bottom() <= card.bottom() + tolerance) &&
                           (cutRight || cutLeft || cutBottom || cutTop) &&
                           (cutRight ||
                            box.right() <= shown.right() + tolerance) &&
                           (cutLeft ||
                            box.left() >= shown.left() - tolerance) &&
                           (cutBottom ||
                            box.bottom() <= shown.bottom() + tolerance) &&
                           (cutTop || box.top() >= shown.top() - tolerance);
                },
            .Why = why};
    }

    // The title, the key and the line of the source of the row of the command,
    // as the palette shows them; empty when there is no such row.
    static QStringList TextsOfRow(QAbstractItemModel* model,
                                  const QString& command) {
        const QHash<int, QByteArray> roles = model->roleNames();
        const int id = roles.key("commandId", -1);
        const int title = roles.key("title", -1);
        const int key = roles.key("key", -1);
        const int plugin = roles.key("plugin", -1);
        for (int row = 0; row < model->rowCount() && id >= 0; ++row) {
            const QModelIndex index = model->index(row, 0);
            if (model->data(index, id).toString() == command) {
                return {
                    model->data(index, title).toString(),
                    model->data(index, key).toString(),
                    model->data(index, plugin).toString() + " · " + command};
            }
        }
        return {};
    }

    // #691: the row of a command with a long key (the title and the key of the
    // row are elided). The key of claude.remove is too long for the card on
    // every platform (Cmd+Shift+Backspace on macOS, Ctrl+Shift+Delete
    // elsewhere, plugins/claude/plugin.json). A problem is the defect when it
    // is `truncated`, of the title or of the key of that row (paletteTitle or
    // paletteKey, with the text of that row); a row of another command, or
    // another item of the row, is not and fails the case.
    //
    // The source line of that row ("claude · claude.remove") is elided by
    // design when the card is narrow ("the id elides", CommandPalette.qml): it
    // is let through, that line of that row only, `truncated` only.
    static Defect LongKey(const QStringList& texts) {
        const auto source = [line = texts[2]](const LayoutProblem& problem) {
            return problem.Kind == "truncated" && problem.Is("paletteSource") &&
                   problem.Text == line;
        };
        return {.Matches =
                    [texts](const LayoutProblem& problem) {
                        return problem.Kind == "truncated" &&
                               ((problem.Is("paletteTitle") &&
                                 problem.Text == texts[0]) ||
                                (problem.Is("paletteKey") &&
                                 problem.Text == texts[1]));
                    },
                .Why =
                    "#691: the title and the key of a row with a long key "
                    "are elided",
                .ByDesign = source};
    }

    // Asks the question of the Restart dialog of the window of `host`: the
    // dialog is the real object, `needed` is what its owner binds (a refused
    // connection in Main.qml, a plugin switch that waits in
    // SettingsWindow.qml).
    QObject* AskRestart(QQuickWindow* host) {
        QObject* const dialog = PopupOf(host, "restartDialog");
        if (dialog == nullptr) {
            return nullptr;
        }
        dialog->setProperty("needed", true);
        QMetaObject::invokeMethod(dialog, "ask",
                                  Q_ARG(QVariant, QVariant::fromValue<QObject*>(
                                                      host->contentItem())));
        return dialog;
    }

    // The way sessions_commands_test asks a question: the key of the command
    // on the row under the cursor.
    QObject* AskToDelete() {
        PressListCommand(Qt::Key_D);
        QObject* const dialog = PanelOf(LIST)->findChild<QObject*>(
            QStringLiteral("sessionsQuestionDialog"));
        return dialog;
    }

    // The agents of the fake claude with a title on the first session.
    bool RenameFirstSession(const QString& title) {
        QJsonArray list =
            QJsonDocument::fromJson(
                ReadFile(QStringLiteral(FIXTURES_DIR "/claude_agents.json")))
                .array();
        QJsonObject first = list.first().toObject();
        first.insert("name", title);
        list.replace(0, first);
        QSaveFile agents(AgentsPath());
        return agents.open(QIODevice::WriteOnly) &&
               agents.write(
                   QJsonDocument(list).toJson(QJsonDocument::Compact)) >= 0 &&
               agents.commit();
    }

    // The click of a user on a button of a window.
    void Click(QQuickWindow* window, QQuickItem* item) {
        QVERIFY(item != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(item->isVisible() && item->width() > 0,
                                 TIMEOUT_MS);
        QTest::mouseClick(
            window, Qt::LeftButton, Qt::NoModifier,
            item->mapToScene(QPointF(item->width() / 2, item->height() / 2))
                .toPoint());
    }

    // A window with a popup that sticks out of it, open, and a button of the
    // window itself that sticks out too; the window is shown. Waits until the
    // popup is open.
    struct PopupScene {
        std::unique_ptr<QQmlEngine> Engine = std::make_unique<QQmlEngine>();
        std::unique_ptr<QObject> Root;
        QQuickWindow* Window = nullptr;
        QQuickItem* PopupItem = nullptr;
    };

    PopupScene MakePopupScene() {
        PopupScene scene;
        QQmlComponent component(scene.Engine.get());
        component.setData(R"(import QtQuick
import QtQuick.Controls
ApplicationWindow {
    width: 300; height: 200; visible: true
    Button { objectName: "ofTheWindow"; x: 250; y: 150; width: 100
             height: 30; text: "Window" }
    Popup { id: popup; objectName: "thePopup"; x: 200; y: 10; width: 150
            height: 60; padding: 0
            contentItem: Button { objectName: "inThePopup"; text: "Popup" } }
    Component.onCompleted: popup.open()
})",
                          QUrl());
        scene.Root.reset(component.create());
        scene.Window = qobject_cast<QQuickWindow*>(scene.Root.get());
        if (scene.Window == nullptr) {
            qWarning().noquote() << component.errorString();
            return scene;
        }
        QObject* const popup = scene.Root->findChild<QObject*>("thePopup");
        if (popup == nullptr || !IsOpen(popup)) {
            scene.Window = nullptr;
            return scene;
        }
        scene.PopupItem = ItemOf(popup);
        return scene;
    }

    // A window written in QML, shown, with the engine that made it.
    struct SceneWindow {
        std::unique_ptr<QQmlEngine> Engine = std::make_unique<QQmlEngine>();
        std::unique_ptr<QObject> Root;
        QQuickWindow* Window = nullptr;
    };

    SceneWindow MakeWindow(const QByteArray& qml) {
        SceneWindow scene;
        QQmlComponent component(scene.Engine.get());
        component.setData("import QtQuick\nimport QtQuick.Controls\n" + qml,
                          QUrl());
        scene.Root.reset(component.create());
        scene.Window = qobject_cast<QQuickWindow*>(scene.Root.get());
        if (scene.Window == nullptr) {
            qWarning().noquote() << component.errorString();
            return scene;
        }
        if (!QTest::qWaitForWindowExposed(scene.Window, TIMEOUT_MS) ||
            !WaitForLayout(scene.Window)) {
            scene.Window = nullptr;
        }
        return scene;
    }

    // The problems of the kind that are of the item with the name.
    static QList<LayoutProblem> Of(const QList<LayoutProblem>& problems,
                                   const QString& kind, const QString& name) {
        QList<LayoutProblem> found;
        for (const LayoutProblem& problem : problems) {
            if (problem.Kind == kind && problem.Concerns(name)) {
                found.append(problem);
            }
        }
        return found;
    }

    std::optional<ScopedEnv> Socket_;
    std::optional<ScopedEnv> Config_;
    std::unique_ptr<SettingsPages> Pages_;
    std::unique_ptr<StatusItems> Items_;
    std::unique_ptr<BottomPanels> Bottom_;

private slots:
    void init() {
        Prepare();
        FailOnWarnings();
    }

    void cleanup() {
        // As main() does: the controllers before the loader and the engine.
        Bottom_.reset();
        Items_.reset();
        Pages_.reset();
        Teardown();
        Config_.reset();
        Socket_.reset();
    }

    // The check walks the overlay of the window, where the items of a popup
    // are: an item of an open popup that is out of the window is reported.
    void TheContentOfAnOpenPopupIsLookedAt() {
        SelectStyleOnce();
        PopupScene scene = MakePopupScene();
        QVERIFY(scene.Window != nullptr && scene.PopupItem != nullptr);
        const QList<LayoutProblem> problems = LayoutProblems(scene.Window);
        QVERIFY2(HasProblem(problems, "outside", "inThePopup"),
                 qPrintable(Lines(problems)));
        QVERIFY2(HasProblem(problems, "outside", "ofTheWindow"),
                 qPrintable(Lines(problems)));
    }

    // With a scope, only the item and what is below it are looked at; what the
    // window shows around it is still what bounds it.
    void TheScopeLimitsTheCheckToAnItemAndWhatIsBelowIt() {
        SelectStyleOnce();
        PopupScene scene = MakePopupScene();
        QVERIFY(scene.Window != nullptr && scene.PopupItem != nullptr);
        const QList<LayoutProblem> problems =
            LayoutProblems(scene.Window, {}, scene.PopupItem);
        QVERIFY2(HasProblem(problems, "outside", "inThePopup"),
                 qPrintable(Lines(problems)));
        QVERIFY2(!HasProblem(problems, "outside", "ofTheWindow"),
                 qPrintable(Lines(problems)));
    }

    // A scope that is not on the screen is nothing to look at, and a sweep of
    // it says so (kind `sweep`, which fails a case) instead of passing.
    void AScopeThatIsClosedIsReported() {
        SelectStyleOnce();
        PopupScene scene = MakePopupScene();
        QVERIFY(scene.Window != nullptr && scene.PopupItem != nullptr);
        QObject* const popup = scene.Root->findChild<QObject*>("thePopup");
        QVERIFY(popup != nullptr);
        QVERIFY(QMetaObject::invokeMethod(popup, "close"));
        QTRY_VERIFY_WITH_TIMEOUT(!scene.PopupItem->isVisible(), TIMEOUT_MS);
        QList<LayoutProblem> problems = SweepProblems(
            scene.Window, {}, {300, 400}, scene.PopupItem, "thePopupItem");
        QVERIFY2(!problems.isEmpty(), "a closed scope passed");
        for (const LayoutProblem& problem : problems) {
            QVERIFY2(problem.Kind == "sweep", qPrintable(problem.Line));
            QVERIFY2(problem.Line.startsWith("window+thePopupItem w="),
                     qPrintable(problem.Line));
        }
        QCOMPARE(problems.size(), 2);
        QVERIFY(!TakeSweepFailures(problems).isEmpty());
    }

    // The sweep takes the least height of the window, with the least width and
    // with the one it has: an item that is cut at the bottom only there is
    // reported, at that height. A window with no least height is swept at its
    // own.
    void TheLeastHeightIsSweptAndAnItemCutThereIsReported() {
        SelectStyleOnce();
        const char* const scene = R"(ApplicationWindow {
    width: 300; height: 300; minimumWidth: 200; minimumHeight: 120
    visible: true
    Button { objectName: "high"; x: 10; y: 10; width: 80; height: 30
             text: "High" }
    Button { objectName: "low"; x: 10; y: 200; width: 80; height: 30
             text: "Low" }
})";
        SceneWindow low = MakeWindow(scene);
        QVERIFY(low.Window != nullptr);
        // The widths at the height the window has: nothing is wrong there.
        QVERIFY(LayoutProblems(low.Window).isEmpty());
        const QList<LayoutProblem> problems =
            SweepProblems(low.Window, {}, {300});
        QVERIFY2(!Of(problems, "outside", "low").isEmpty(),
                 qPrintable(Lines(problems)));
        for (const LayoutProblem& problem : problems) {
            QVERIFY2(problem.Kind == "outside" && problem.Concerns("low") &&
                         problem.Height == 120,
                     qPrintable(problem.Line));
            QVERIFY2(problem.Line.startsWith(
                         QString("window w=%1 h=120: ").arg(problem.Width)),
                     qPrintable(problem.Line));
        }
        // The button, at the two widths of the least height.
        QCOMPARE(std::ranges::count_if(problems,
                                       [](const LayoutProblem& problem) {
                                           return problem.Is("low");
                                       }),
                 2);
        QCOMPARE(low.Window->size(), QSize(300, 300));

        // The same with no least height: swept at its own height, nothing seen.
        SceneWindow free = MakeWindow(QByteArray(scene).replace(
            "minimumHeight: 120", "minimumHeight: 0"));
        QVERIFY(free.Window != nullptr);
        const QList<LayoutProblem> none = SweepProblems(free.Window, {}, {300});
        QVERIFY2(none.isEmpty(), qPrintable(Lines(none)));
    }

    // After the sweep the window is back at its first size, and the layout is
    // compared with the one before: an item that keeps what a narrow window
    // made of it is `not-restored`, naming both boxes. What follows the width,
    // and what a Flickable scrolls (its position is state, not layout, and here
    // it stays where the narrow window left it), is not.
    void AnItemThatKeepsTheGeometryOfANarrowWindowIsReported() {
        SelectStyleOnce();
        SceneWindow scene = MakeWindow(R"(ApplicationWindow {
    id: win
    width: 300; height: 200; visible: true
    property bool narrow: false
    onWidthChanged: if (width < 250) { narrow = true; flick.contentY = 80 }
    Button { objectName: "stuck"; x: win.narrow ? 10 : 50; y: 10; width: 80
             height: 30; text: "Stuck" }
    Button { objectName: "follows"; x: win.width < 250 ? 10 : 50; y: 50
             width: 80; height: 30; text: "Follows" }
    Flickable { id: flick; objectName: "scrolled"; y: 90; width: 180
        height: 100; contentHeight: 600; clip: true
        Button { objectName: "inScrolled"; y: 100; width: 80; height: 30
                 text: "In" } }
})");
        QVERIFY(scene.Window != nullptr);
        const QList<LayoutProblem> problems =
            SweepProblems(scene.Window, {}, {200, 300});
        // The button and what is in it (its label); nothing else.
        QVERIFY2(!problems.isEmpty(), qPrintable(Lines(problems)));
        for (const LayoutProblem& problem : problems) {
            QVERIFY2(
                problem.Kind == "not-restored" && problem.Concerns("stuck"),
                qPrintable(problem.Line));
        }
        const QList<LayoutProblem> stuck =
            Of(problems, "not-restored", "stuck");
        const auto button = std::ranges::find_if(
            stuck,
            [](const LayoutProblem& problem) { return problem.Is("stuck"); });
        QVERIFY2(button != stuck.end(), qPrintable(Lines(problems)));
        QVERIFY2(button->Line.startsWith("window w=300 h=200: not-restored: "),
                 qPrintable(button->Line));
        QVERIFY2(button->Line.contains("was [x=50.0 y=10.0 80.0x30.0], is "
                                       "[x=10.0 y=10.0 80.0x30.0]"),
                 qPrintable(button->Line));
        QCOMPARE(scene.Window->size(), QSize(300, 200));
    }

    // `between` adds widths between the least and the one the window has: a
    // layout that breaks only in a range of them is not seen from the three
    // points.
    void TheFinerWidthsFindALayoutThatBreaksOnlyInABand() {
        SelectStyleOnce();
        SceneWindow scene = MakeWindow(R"(ApplicationWindow {
    id: win
    width: 600; height: 200; minimumWidth: 300; visible: true
    Button { objectName: "band"
             x: win.width > 420 && win.width < 480 ? 1000 : 10
             y: 10; width: 80; height: 30; text: "Band" }
})");
        QVERIFY(scene.Window != nullptr);
        const QList<int> three = SweepWidths(scene.Window);
        QVERIFY(three.startsWith(300) && three.contains(600) &&
                !three.contains(450));
        const QList<int> finer = SweepWidths(scene.Window, 3);
        for (const int width : {300, 375, 450, 525, 600}) {
            QVERIFY2(finer.contains(width), qPrintable(QString::number(width)));
        }
        QCOMPARE(finer.size(), three.size() + 3);
        const QList<LayoutProblem> coarse = SweepProblems(scene.Window);
        QVERIFY2(coarse.isEmpty(), qPrintable(Lines(coarse)));
        const QList<LayoutProblem> found =
            SweepProblems(scene.Window, {}, finer);
        QVERIFY2(!Of(found, "outside", "band").isEmpty(),
                 qPrintable(Lines(found)));
        for (const LayoutProblem& problem : found) {
            QVERIFY2(problem.Width == 450, qPrintable(problem.Line));
        }
    }

    // The window of the shell the Help menu or the toolbar opens
    // (about_window_test: Main.qml's openAbout), at its own width and wider.
    void TheAboutWindowFitsAtEveryWidth() {
        BootWindow();
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(QMetaObject::invokeMethod(Root(), "openAbout"));
        auto* const about = Root()->findChild<QQuickWindow*>("aboutWindow");
        QVERIFY(about != nullptr);
        about->setProperty("opensUrls", false);
        QVERIFY(QTest::qWaitForWindowExposed(about, TIMEOUT_MS));
        const int own = about->width();
        Judge(SweepProblems(about, {}, {own, 2 * own}));
    }

    // Report a Bug (bug_report_dialog_test: Main.qml's reportBug), as the form
    // that asks and as the answer that says where the zip is.
    void TheBugReportDialogFitsAtEveryWidthOfTheMainWindow() {
        BootWindow();
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(QMetaObject::invokeMethod(Root(), "reportBug"));
        QObject* const dialog = PopupOf(Window(), "bugReportDialog");
        QVERIFY(dialog != nullptr && IsOpen(dialog));
        // The form is the taller of its two states (the dialog is lower once
        // the zip is written): the defect is judged by the form, against the
        // least height the sweep has found (the strip with the buttons).
        QList<LayoutProblem> problems = PopupProblems(Window(), dialog);
        const Defect fixedSize = FixedSize(Window(), dialog);
        dialog->setProperty("outputDirectory", Dir_->filePath("reports"));
        QVERIFY(QMetaObject::invokeMethod(dialog, "create"));
        QVERIFY(dialog->property("done").toBool());
        problems += PopupProblems(Window(), dialog);
        Judge(problems, fixedSize);
    }

    // The question before Restart roostd, in the main window (the banner of a
    // refused connection, daemon_restart_test) and in the settings window (the
    // callout of the Plugins page, plugins_restart_test). Those two need a
    // daemon that refuses and a plugin that waits for a restart; the dialog is
    // the real object of each window, asked directly with `needed` set.
    void TheRestartDialogFitsAtEveryWidthOfTheMainWindow() {
        BootWindow();
        if (QTest::currentTestFailed()) {
            return;
        }
        QObject* const dialog = AskRestart(Window());
        QVERIFY(dialog != nullptr && IsOpen(dialog));
        Judge(PopupProblems(Window(), dialog), FixedSize(Window(), dialog));
    }

    void TheRestartDialogFitsAtEveryWidthOfTheSettingsWindow() {
        BootWindow();
        if (QTest::currentTestFailed()) {
            return;
        }
        QQuickWindow* const settings = OpenSettings({{"category", "plugins"}});
        QVERIFY(settings != nullptr);
        QObject* const dialog = AskRestart(settings);
        QVERIFY(dialog != nullptr && IsOpen(dialog));
        Judge(PopupProblems(settings, dialog));
    }

    // Add key (settings_window_test: the button of a row of the Keys page),
    // while it waits for the key, with the warning of a key that another
    // command has, and with what the daemon refused with.
    void TheKeyCaptureDialogFitsAtEveryWidthOfTheSettingsWindow() {
        BootWindow();
        if (QTest::currentTestFailed()) {
            return;
        }
        QQuickWindow* const settings = OpenSettings({{"category", "keys"}});
        QVERIFY(settings != nullptr);
        QQuickItem* add = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT(
            (add = Named(settings, "addKeyButton")) != nullptr &&
                add->width() > 0,
            TIMEOUT_MS);
        QVERIFY(QMetaObject::invokeMethod(add, "clicked"));
        QObject* const dialog = PopupOf(settings, "keyCaptureDialog");
        QVERIFY(dialog != nullptr && IsOpen(dialog));
        QList<LayoutProblem> problems = PopupProblems(settings, dialog);
        dialog->setProperty(
            "conflict",
            "Ctrl+Shift+Alt+Backspace is bound to Move the keyboard to the "
            "next panel of the window; it will lose this key");
        problems += PopupProblems(settings, dialog);
        dialog->setProperty("conflict", "");
        dialog->setProperty(
            "problem",
            "roostd refused the key: the keymap file cannot be written, "
            "its directory is read-only");
        problems += PopupProblems(settings, dialog);
        Judge(problems);
    }

    // The links of a panel (layout_edit_test: layout.editLinks with the
    // keyboard in the terminal), and the same with names and a choice as long
    // as a layout of a person can have.
    void TheLinkEditorFitsAtEveryWidthOfTheMainWindow() {
        BootWindow();
        if (QTest::currentTestFailed()) {
            return;
        }
        QQuickItem* const terminal = Slot(TERMINAL);
        QVERIFY(terminal != nullptr);
        terminal->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(terminal->hasActiveFocus(), TIMEOUT_MS);
        Api_->Commands().Run("layout.editLinks");
        QObject* dialog = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT(
            (dialog = PopupOf(Window(), "linkEditor")) != nullptr &&
                dialog->property("visible").toBool(),
            TIMEOUT_MS);
        QVERIFY(IsOpen(dialog));
        QTRY_VERIFY_WITH_TIMEOUT(
            Named(Window(), "linkInput_session") != nullptr, TIMEOUT_MS);
        QList<LayoutProblem> problems = PopupProblems(Window(), dialog);
        const QString longName = "a-list-of-sessions-of-the-second-project";
        const QVariantMap state{
            {"instance", "the-terminal-of-the-second-project"},
            {"panel", "terminal.view"},
            {"inputs",
             QVariantList{QVariantMap{
                 {"input", "session"},
                 {"type", "SessionRef"},
                 {"from", longName},
                 {"output", "selected"},
                 {"problem", "no such panel"},
                 {"choices", QVariantList{QVariantMap{
                                 {"from", longName},
                                 {"output", "selected"},
                                 {"label", longName + ".selected"}}}}}}}};
        QVERIFY(QMetaObject::invokeMethod(dialog, "show",
                                          Q_ARG(QVariant, QVariant(state))));
        QTRY_VERIFY_WITH_TIMEOUT(
            dialog->property("title").toString().contains("second-project"),
            TIMEOUT_MS);
        problems += PopupProblems(Window(), dialog);
        // The header elides the title of the panel, by design
        // (`elide: Text.ElideRight` in LinkEditor.qml): it is let through,
        // that header with that text only, `truncated` only. The labels of the
        // inputs are not.
        Defect defect = FixedSize(Window(), dialog);
        defect.ByDesign = [title = dialog->property("title").toString()](
                              const LayoutProblem& problem) {
            return problem.Kind == "truncated" && problem.Own.isEmpty() &&
                   problem.Text == title;
        };
        Judge(problems, defect);
    }

    // The dialog that a refused start opens (sessions_trust_test: the form,
    // a task, Enter, with a fake claude that refuses with no terminal); the
    // directory is the one of the session under the cursor, a path of a
    // temporary directory as long as the paths of a person are.
    void TheTrustDialogFitsAtEveryWidthOfTheMainWindow() {
        BootWindow(REFUSING_CLAUDE);
        if (QTest::currentTestFailed()) {
            return;
        }
        Click(Window(),
              PanelOf(LIST)->findChild<QQuickItem*>("sessionsNewButton"));
        QTRY_VERIFY_WITH_TIMEOUT(PanelOf(LIST)->property("newOpen").toBool(),
                                 TIMEOUT_MS);
        QQuickItem* const task =
            PanelOf(LIST)->findChild<QQuickItem*>("sessionsNewTask");
        QVERIFY(task != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(task->hasActiveFocus(), TIMEOUT_MS);
        for (const QChar c : QStringLiteral("Ship it")) {
            QTest::sendKeyEvent(QTest::Click, Window(),
                                static_cast<Qt::Key>(c.toUpper().unicode()),
                                QString(c), Qt::NoModifier);
        }
        Press(Qt::Key_Return);
        QObject* dialog = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT((dialog = PanelOf(LIST)->findChild<QObject*>(
                                      "sessionsTrustDialog")) != nullptr &&
                                     dialog->property("visible").toBool(),
                                 TIMEOUT_MS);
        QVERIFY(IsOpen(dialog));
        // The folder is a path with no space, which the text wraps at its
        // slashes and hyphens: the check, which breaks at white space, takes
        // the path for a word that does not fit.
        Judge(PopupProblems(Window(), dialog, {"sessionsTrustText"}),
              FixedSize(Window(), dialog));
    }

    // Delete "<title>"? (sessions_commands_test: the key of the command on the
    // row under the cursor).
    void TheQuestionOfTheSessionsPanelFitsAtEveryWidthOfTheMainWindow() {
        BootWindow();
        if (QTest::currentTestFailed()) {
            return;
        }
        QObject* const dialog = AskToDelete();
        QVERIFY(dialog != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(dialog->property("visible").toBool(),
                                 TIMEOUT_MS);
        QVERIFY(IsOpen(dialog));
        Judge(PopupProblems(Window(), dialog), FixedSize(Window(), dialog));
    }

    void TheQuestionWithALongTitleFitsAtEveryWidthOfTheMainWindow() {
        // The title is in the file before the daemon starts, so that it is in
        // the first list: a rename alone is not told by the adapter
        // (adapter.cpp OnPolled tells a new session, a changed state and a
        // removed one), so a list that is already read never shows it.
        BootWindow(FAKE_CLAUDE,
                   [this] { return RenameFirstSession(LONG_TITLE); });
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_COMPARE_WITH_TIMEOUT(Role(ViewRow(0), "title").toString(),
                                  LONG_TITLE, TIMEOUT_MS);
        QObject* const dialog = AskToDelete();
        QVERIFY(dialog != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(dialog->property("visible").toBool(),
                                 TIMEOUT_MS);
        QVERIFY(IsOpen(dialog));
        // The heading elides the title of a session, by design: the heading
        // is a line, and the question below it says what goes.
        Judge(PopupProblems(Window(), dialog, {"sessionsQuestionTitle"}),
              FixedSize(Window(), dialog));
    }

    // The palette (palette_test: the command shell.palette), with every
    // command of the plugins listed, and with a query that leaves none.
    void TheCommandPaletteFitsAtEveryWidthOfTheMainWindow() {
        BootWindow();
        if (QTest::currentTestFailed()) {
            return;
        }
        Api_->Commands().Run("shell.palette");
        QObject* dialog = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT(
            (dialog = PopupOf(Window(), "commandPalette")) != nullptr &&
                dialog->property("visible").toBool(),
            TIMEOUT_MS);
        QVERIFY(IsOpen(dialog));
        auto* const model =
            Root()->findChild<QAbstractItemModel*>("paletteModel");
        if (model == nullptr) {
            QFAIL("the palette has no model");
        }
        QVERIFY(model->rowCount() > 10);
        const QStringList longKey = TextsOfRow(model, "claude.remove");
        QVERIFY2(longKey.size() == 3, "the row of claude.remove is not there");
        QList<LayoutProblem> problems = PopupProblems(Window(), dialog);
        QQuickItem* const field = Named(Window(), "paletteField");
        QVERIFY(field != nullptr);
        QVERIFY(field->setProperty("text", ">no command has these words"));
        QTRY_COMPARE_WITH_TIMEOUT(model->rowCount(), 0, TIMEOUT_MS);
        problems += PopupProblems(Window(), dialog);
        Judge(problems, {LongKey(longKey), FixedSize(Window(), dialog)});
    }

    // The list of a FormComboBox of the settings window (the Theme box of the
    // Appearance page), opened with the mouse (combo_popup.hpp).
    void TheListOfAFormComboBoxFitsAtEveryWidthOfTheSettingsWindow() {
        BootWindow();
        if (QTest::currentTestFailed()) {
            return;
        }
        QQuickWindow* const settings =
            OpenSettings({{"category", "appearance"}});
        QVERIFY(settings != nullptr);
        QQuickItem* box = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT(
            (box = Named(settings, "themeBox")) != nullptr && box->width() > 0,
            TIMEOUT_MS);
        QVERIFY(!OpenedRowTexts(settings, box, 1, TIMEOUT_MS).isEmpty());
        auto* const popup = box->property("popup").value<QObject*>();
        QVERIFY(popup != nullptr);
        Judge(PopupProblems(settings, popup, {}, "themeBoxList"));
    }

    // The lists of the filters of the log panel (log_panel_test: the command
    // logs.togglePanel).
    void TheListOfTheLogPanelFitsAtEveryWidthOfTheMainWindow() {
        BootWindow();
        if (QTest::currentTestFailed()) {
            return;
        }
        Api_->Commands().Run("logs.togglePanel");
        QQuickItem* box = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT(
            (box = Named(Window(), "logLevelFilter")) != nullptr &&
                box->width() > 0 && box->isVisible(),
            TIMEOUT_MS);
        QVERIFY(WaitForLayout(Window()));
        QVERIFY(!OpenedRowTexts(Window(), box, 2, TIMEOUT_MS).isEmpty());
        auto* const popup = box->property("popup").value<QObject*>();
        QVERIFY(popup != nullptr);
        Judge(PopupProblems(Window(), popup, {}, "logLevelList"));
    }

    // The lists of the form of a new session (sessions_trust_test: the form
    // and its agent and category boxes).
    void TheListsOfTheSessionsFormFitAtEveryWidthOfTheMainWindow() {
        BootWindow();
        if (QTest::currentTestFailed()) {
            return;
        }
#ifdef Q_OS_MACOS
        // Offscreen the menu bar of macOS is a row of the window, and the
        // strip of the field takes a row too: the form is as high as it is on
        // Linux, where the strip is the only row, so the boxes are in view.
        if (auto* const bar =
                Window()->findChild<QQuickItem*>("menuBarLoader")) {
            Window()->resize(Window()->width(),
                             Window()->height() + qRound(bar->height()));
        }
#endif
        Click(Window(),
              PanelOf(LIST)->findChild<QQuickItem*>("sessionsNewButton"));
        QTRY_VERIFY_WITH_TIMEOUT(PanelOf(LIST)->property("newOpen").toBool(),
                                 TIMEOUT_MS);
        QList<LayoutProblem> problems;
        for (const char* name : {"sessionsNewAgent", "sessionsNewCategory"}) {
            QQuickItem* box = nullptr;
            QTRY_VERIFY_WITH_TIMEOUT(
                (box = PanelOf(LIST)->findChild<QQuickItem*>(name)) !=
                        nullptr &&
                    box->width() > 0 && box->isVisible(),
                TIMEOUT_MS);
            // The form scrolls when the window is low: the user scrolls to a
            // box that is below the view before opening it.
            auto* const scroll =
                PanelOf(LIST)->findChild<QQuickItem*>("sessionsNewScroll");
            QVERIFY(scroll != nullptr);
            QMetaObject::invokeMethod(
                scroll, "reveal", Q_ARG(QVariant, QVariant::fromValue(box)));
            QVERIFY(WaitForLayout(Window()));
            QVERIFY2(!OpenedRowTexts(Window(), box, 1, TIMEOUT_MS).isEmpty(),
                     name);
            auto* const popup = box->property("popup").value<QObject*>();
            QVERIFY(popup != nullptr);
            problems +=
                PopupProblems(Window(), popup, {}, QString(name) + "List");
            popup->metaObject()->invokeMethod(popup, "close");
            QTRY_VERIFY_WITH_TIMEOUT(!popup->property("visible").toBool(),
                                     TIMEOUT_MS);
        }
        Judge(problems);
    }

    // The page of a plugin in the settings window: the notifications plugin,
    // which the harness links with its page (notifications_settings_test). The
    // window has the pages only with SettingsPages next to it, as main() makes
    // it: the pilot did not.
    void ThePageOfAPluginFitsAtEveryWidthOfTheSettingsWindow() {
        BootWindow();
        if (QTest::currentTestFailed()) {
            return;
        }
        QQuickWindow* const settings =
            OpenSettings({{"plugin", "notifications"}});
        QVERIFY(settings != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(
            Named(settings, "pluginSettings") != nullptr &&
                Named(settings, "pluginSettings")->isVisible() &&
                Named(settings, "addCommand") != nullptr &&
                Named(settings, "addCommand")->width() > 0,
            TIMEOUT_MS);
        Judge(SweepProblems(settings));
    }
};

QTEST_MAIN(LayoutCheckDialogsTest)
#include "layout_check_dialogs_test.moc"
