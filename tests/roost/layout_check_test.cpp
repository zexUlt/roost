// The check of the geometry of a window (tests/helpers/layout_check.hpp) at the
// widths it can have, on the settings window, with a release offered, and on
// the main window; and the rules of the check on small scenes.

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQmlExtensionPlugin>
#include <QQuickItem>
#include <QQuickWindow>
#include <QTest>

#include <algorithm>
#include <cmath>
#include <functional>
#include <memory>
#include <optional>

#include "helpers/layout_check.hpp"
#include "helpers/layout_window.hpp"
#include "helpers/release_server.hpp"
#include "helpers/scoped_env.hpp"
#include "helpers/sessions_window.hpp"
#include "qml_api/updates.hpp"

using namespace roost;
using namespace roost::testing;

Q_IMPORT_QML_PLUGIN(Roost_ApiPlugin)
Q_IMPORT_QML_PLUGIN(Roost_ShellPlugin)

namespace {

// The answer of the releases API for a release newer than any build, with the
// packages of both platforms among its assets: the offer has both buttons, the
// install and the release page. No file of it is fetched.
QByteArray OfferedRelease() {
    QJsonArray assets;
    for (const QString& name :
         {"roost-9.9.9-macos-arm64.dmg", "roost-9.9.9-macos-x86_64.dmg",
          "roost-x86_64.AppImage", "roost-aarch64.AppImage", "SHA256SUMS",
          "SHA256SUMS.minisig"}) {
        assets.append(QJsonObject{
            {"name", name},
            {"browser_download_url", "http://127.0.0.1:9/" + name}});
    }
    return QJsonDocument(QJsonObject{{"tag_name", "v9.9.9"},
                                     {"html_url", RELEASE_PAGE},
                                     {"draft", false},
                                     {"prerelease", false},
                                     {"assets", assets}})
        .toJson(QJsonDocument::Compact);
}

// The items that the check says are a problem and are not one. The keys page
// elides the title and the command of a row (Text.ElideRight) in the 180 px
// column that is its least width: at the least width of the window a long one
// is cut, by design. The sessions panel says why it has no list ("codex: the
// backend of codex is not running" in this test) in a text that wraps to the
// width of the panel, by design, though one line of it is short.
const QStringList ALLOWED{"keymapTitle", "keymapCommand",
                          "sessionsUnavailable"};

// #682: at the least width the status text of the update strip gets no width
// next to its buttons, and the last of them is out of the window. The strip is
// the same at the least height, and the text is squeezed (a label of a few
// words on three lines) on the way up from the least width.
const QList<Known> UPDATE_STRIP{{"zero-size", "updateText"},
                                {"outside", "updateDismissButton"}};

constexpr double TOLERANCE = 0.5;

// The width that the item of the known defect of a narrow window has at the
// size the window has: such a defect is the item narrower than it is there.
struct OwnWidths {
    double UpdateText = 0;
};

bool AtTheHeightOfTheWindow(const LayoutProblem& problem,
                            const QQuickWindow* window) {
    return problem.Height == window->height() ||
           problem.Height == window->minimumHeight();
}

// #682, on the way up from the least width: the status text of the update strip
// is squeezed by its buttons. A problem is the defect when it is
//  - `squeezed` of updateText itself (by objectName);
//  - at a width less than the one the window has, at its height or at its least
//    height;
//  - of a text that has a width and is narrower than it is at the size the
//    window has (a text that is squeezed at its own width is something else).
bool IsSqueezedUpdateText(const LayoutProblem& problem,
                          const QQuickWindow* window, const OwnWidths& own) {
    return problem.Kind == "squeezed" && problem.Is("updateText") &&
           problem.Width < window->width() &&
           AtTheHeightOfTheWindow(problem, window) &&
           problem.Size.width() > 0 &&
           problem.Size.width() < own.UpdateText - TOLERANCE;
}

// The main window is swept at this many widths between the least and the one it
// has, on top of the three points of every sweep: a breakpoint of its layout
// (a wrap, a panel that hides) shows only in a range of widths.
constexpr int FINER_WIDTHS = 6;

// The problems of a scene written in QML, in a window of 300x200 that is not
// shown: what the rules of the check say of it.
QList<LayoutProblem> SceneProblems(const QByteArray& qml) {
    QQmlEngine engine;
    QQmlComponent component(&engine);
    component.setData("import QtQuick\nimport QtQuick.Controls\n" + qml,
                      QUrl());
    QObject* const made = component.create();
    if (made == nullptr) {
        qWarning().noquote() << component.errorString();
        return {{.Kind = "scene",
                 .Names = {},
                 .Window = {},
                 .Line = component.errorString()}};
    }
    auto* const item = qobject_cast<QQuickItem*>(made);
    QQuickWindow window;
    window.resize(300, 200);
    window.show();
    if (!QTest::qWaitForWindowExposed(&window, TIMEOUT_MS)) {
        delete made;
        return {{.Kind = "scene",
                 .Names = {},
                 .Window = {},
                 .Line = "the window was not exposed"}};
    }
    item->setParentItem(window.contentItem());
    const QList<LayoutProblem> problems = LayoutProblems(&window);
    delete made;
    return problems;
}

bool HasProblem(const QList<LayoutProblem>& problems, const QString& kind,
                const QString& name) {
    return std::ranges::any_of(problems, [&](const LayoutProblem& problem) {
        return problem.Kind == kind && problem.Concerns(name);
    });
}

}  // namespace

class LayoutCheckTest : public LayoutWindow {
    Q_OBJECT

private:
    // The window with a release offered that it can install: the offer is on
    // the strip and on the Updates page, with both buttons.
    void BootWithAnOffer() {
        Server_ = std::make_unique<ReleaseServer>();
        QVERIFY(Server_->Listening());
        Server_->Answer(200, OfferedRelease());
        Url_.emplace("ROOST_TEST_UPDATES_URL", Server_->Url().toUtf8());
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        Updates& updates = *Singleton_->updates();
        updates.setInstallTarget(Dir_->filePath("Applications/roost"));
        QTRY_VERIFY_WITH_TIMEOUT(updates.canInstall(), TIMEOUT_MS);
        QQuickItem* const strip = Root()->findChild<QQuickItem*>("updateStrip");
        QVERIFY(strip != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(strip->isVisible(), TIMEOUT_MS);
    }

    QQuickWindow* OpenSettings() {
        QMetaObject::invokeMethod(
            Root(), "openSettings",
            Q_ARG(QVariant, QVariant(QVariantMap{{"category", "updates"}})));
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

    // The main window with an offer, at its least width, at the one it opens
    // with and at twice that, and at the widths between the least and its own,
    // at its height and at its least; the problems of all of it. The window has
    // a least height: a sweep that did not take it fails.
    // `layout`, when given, replaces the one the window opens with.
    QList<LayoutProblem> MainWindowProblems(
        const std::optional<Layout>& layout = {},
        const QStringList& instances = {}) {
        BootWithAnOffer();
        if (QTest::currentTestFailed()) {
            return {};
        }
        if (layout) {
            Shell_->SetLayout(*layout);
            if (!QTest::qWaitFor(
                    [&] {
                        return std::ranges::all_of(
                            instances, [this](const QString& instance) {
                                return PanelByInstance(instance) != nullptr;
                            });
                    },
                    TIMEOUT_MS)) {
                QTest::qFail("the panels of the layout did not come up",
                             __FILE__, __LINE__);
                return {};
            }
        }
        QQuickWindow* const main = Window();
        // The buttons of the strip are shown on every platform here (macOS
        // hides them: its menu bar holds them): the strip is checked as Linux
        // has it: with no room kept for the traffic lights, which the buttons
        // and the field would not fit beside at the least width.
        if (!Root()->setProperty("toolButtons", true) ||
            !Root()->setProperty("trafficLightsReserved", false)) {
            QTest::qFail(
                "the window has no toolButtons or trafficLightsReserved",
                __FILE__, __LINE__);
            return {};
        }
        // The strip with the buttons is higher than the one without them, and
        // so is the least height of the window; the widths below are taken
        // from its least width. Both are bound to the layout: the sweep waits
        // for it to take the buttons in and settle.
        if (!roost::testing::WaitForLayout(main)) {
            QTest::qFail("the layout did not settle with the tool buttons",
                         __FILE__, __LINE__);
            return {};
        }
        return SweepProblems(
            main, ALLOWED, SweepWidths(main, FINER_WIDTHS), nullptr, {},
            {.NeedLeastHeight = true, .AllWidthsAtLeastHeight = true});
    }

    // The widths of the items of the known defects at the size the window has
    // (it is back at it after a sweep).
    OwnWidths WidthsAtTheSizeOfTheWindow() {
        // The items of the panels are children of the tree of items, not
        // always of the objects of the root.
        const auto width = [this](const QString& name) {
            const std::function<const QQuickItem*(const QQuickItem*)> find =
                [&](const QQuickItem* item) -> const QQuickItem* {
                if (item->objectName() == name) {
                    return item;
                }
                for (const QQuickItem* const child : item->childItems()) {
                    if (const QQuickItem* const found = find(child)) {
                        return found;
                    }
                }
                return nullptr;
            };
            const QQuickItem* const item = find(Window()->contentItem());
            return item != nullptr ? item->width() : 0.0;
        };
        return {.UpdateText = width("updateText")};
    }

    std::unique_ptr<ReleaseServer> Server_;
    std::optional<ScopedEnv> Url_;

private slots:
    void init() {
        Prepare();
        FailOnWarnings();
    }

    void cleanup() {
        Teardown();
        Url_.reset();
        Server_.reset();
    }

    // Every page of the settings window, with an offer on the Updates page
    // (its status text, the install button and the release page button), at the
    // least width of the window, at the one it opens with and at twice that.
    void EveryPageOfTheSettingsWindowFitsAtEveryWidth() {
        BootWithAnOffer();
        if (QTest::currentTestFailed()) {
            return;
        }
        QQuickWindow* const settings = OpenSettings();
        QVERIFY(settings != nullptr);
        const QVariantList categories =
            settings->property("categories").toList();
        QVERIFY(categories.size() >= 4);
        QList<LayoutProblem> problems;
        for (const QVariant& category : categories) {
            const QString key = category.toMap().value("key").toString();
            QMetaObject::invokeMethod(settings, "chooseCategory",
                                      Q_ARG(QVariant, QVariant(key)));
            QTRY_COMPARE_WITH_TIMEOUT(settings->property("shownKey").toString(),
                                      key, TIMEOUT_MS);
            if (key == "updates") {
                // The offer is there, with both buttons: the row of #681.
                for (const char* name :
                     {"updatesOfferText", "updatesInstallButton",
                      "updatesReleaseButton"}) {
                    QQuickItem* const item =
                        settings->findChild<QQuickItem*>(name);
                    QVERIFY2(item != nullptr, name);
                    QTRY_VERIFY2_WITH_TIMEOUT(item->isVisible(), name,
                                              TIMEOUT_MS);
                }
            }
            problems += SweepProblems(settings, ALLOWED);
        }
        QVERIFY2(problems.isEmpty(), qPrintable(Lines(problems)));
    }

    // The update strip of the main window, with an offer, from its least width
    // up, at its height and at the least. Its status text, its buttons: none is
    // out of the window or without a width, but the known defect of the strip
    // at the narrow widths (#682); any other problem of the strip, at any size,
    // fails the case.
    void TheUpdateStripFitsAtEveryWidthOfTheMainWindow() {
        QList<LayoutProblem> problems = MainWindowProblems();
        if (QTest::currentTestFailed()) {
            return;
        }
        const QList<LayoutProblem> failures = TakeSweepFailures(problems);
        QVERIFY2(failures.isEmpty(), qPrintable(Lines(failures)));
        QList<LayoutProblem> strip;
        for (const LayoutProblem& problem : problems) {
            if (problem.Concerns("updateStrip")) {
                strip.append(problem);
            }
        }
        const QQuickWindow* const main = Window();
        const OwnWidths own = WidthsAtTheSizeOfTheWindow();
        QVERIFY(own.UpdateText > 0);
        QList<LayoutProblem> known = TakeKnown(
            strip, UPDATE_STRIP, main->minimumWidth(), main->height());
        known += TakeKnown(strip, UPDATE_STRIP, main->minimumWidth(),
                           main->minimumHeight());
        known += TakeIf(strip, [main, own](const LayoutProblem& problem) {
            return IsSqueezedUpdateText(problem, main, own);
        });
        QVERIFY2(strip.isEmpty(), qPrintable(Lines(strip)));
        // The defect shows where the window is at its least width with no
        // panel that widens it (lists hidden, one panel); in the default layout
        // the panels make the window wide enough, so it may be absent: the case
        // does not fail for that, and does not pass a defect that is there.
        if (!known.isEmpty()) {
            QEXPECT_FAIL("", "#682: the update strip at the least width",
                         Continue);
            QVERIFY2(known.isEmpty(), qPrintable(Lines(known)));
        }
    }

    // What the same sweep finds elsewhere in the main window: nothing, at any
    // width and at the least height (#688, #692, #698).
    void TheRestOfTheMainWindowFitsAtEveryWidth() {
        QList<LayoutProblem> problems = MainWindowProblems();
        if (QTest::currentTestFailed()) {
            return;
        }
        const QList<LayoutProblem> failures = TakeSweepFailures(problems);
        QVERIFY2(failures.isEmpty(), qPrintable(Lines(failures)));
        QList<LayoutProblem> others;
        for (const LayoutProblem& problem : problems) {
            if (!problem.Concerns("updateStrip")) {
                others.append(problem);
            }
        }
        // The status text of the terminal wraps by words, by design: in a
        // narrow panel two lines of a short text are not a squeeze. A word
        // that does not fit ("the widest word needs") stays a problem.
        TakeIf(others, [](const LayoutProblem& problem) {
            return problem.Kind == "squeezed" && problem.Is("terminalStatus") &&
                   problem.Line.contains("for 2 lines") &&
                   !problem.Line.contains("widest word");
        });
        QVERIFY2(others.isEmpty(), qPrintable(Lines(others)));
    }

    // Two lists one above the other, no terminal: at the least height of the
    // window each list gets what its head needs (#698) and none is cut by the
    // window or by its panel.
    void TwoListsOneAboveTheOtherFitAtTheLeastHeight() {
        LayoutNode first;
        first.Instance = "list";
        first.Panel = LIST;
        LayoutNode second;
        second.Instance = "list2";
        second.Panel = LIST;
        QList<LayoutProblem> problems = MainWindowProblems(
            Stacked({std::move(first), std::move(second)}), {"list", "list2"});
        if (QTest::currentTestFailed()) {
            return;
        }
        const QList<LayoutProblem> failures = TakeSweepFailures(problems);
        QVERIFY2(failures.isEmpty(), qPrintable(Lines(failures)));
        QList<LayoutProblem> others;
        for (const LayoutProblem& problem : problems) {
            if (!problem.Concerns("updateStrip")) {
                others.append(problem);
            }
        }
        QVERIFY2(others.isEmpty(), qPrintable(Lines(others)));
    }

    // An item cut by a clipping parent, even in part, is outside.
    void AnItemHalfCutByAClipIsReported() {
        const QByteArray qml = R"(Item {
            Item { width: 100; height: 100; clip: true
                Button { objectName: "cut"; x: 60; y: 10; width: 80
                         height: 30; text: "Half" }
                Button { objectName: "whole"; x: 10; y: 60; width: 80
                         height: 30; text: "Whole" } } })";
        const QList<LayoutProblem> problems = SceneProblems(qml);
        QVERIFY2(HasProblem(problems, "outside", "cut"),
                 qPrintable(Lines(problems)));
        QVERIFY2(!HasProblem(problems, "outside", "whole"),
                 qPrintable(Lines(problems)));
    }

    // What a Flickable scrolls out of its box is not a problem, along the axis
    // it scrolls; the box of the Flickable is, when it is not in the window.
    void WhatAFlickableScrollsOutIsNotReportedButItsBoxIs() {
        const QByteArray scrolled = R"(Item {
            Flickable { objectName: "list"; width: 300; height: 100
                contentHeight: 400; clip: true
                Button { objectName: "below"; y: 150; width: 80; height: 30
                         text: "Below" }
                Button { objectName: "edge"; y: 80; width: 80; height: 30
                         text: "Edge" } } })";
        const QList<LayoutProblem> fine = SceneProblems(scrolled);
        QVERIFY2(fine.isEmpty(), qPrintable(Lines(fine)));
        // A list taller than the window: its box is half out, whatever it
        // scrolls.
        const QByteArray tall = R"(Item {
            Flickable { objectName: "list"; width: 300; height: 400
                contentHeight: 800; clip: true
                Button { objectName: "below"; y: 600; width: 80; height: 30
                         text: "Below" } } })";
        const QList<LayoutProblem> problems = SceneProblems(tall);
        QVERIFY2(HasProblem(problems, "outside", "list"),
                 qPrintable(Lines(problems)));
        QVERIFY2(!HasProblem(problems, "outside", "below"),
                 qPrintable(Lines(problems)));
    }

    // A word that does not fit is squeezed, in plain text; the same words in
    // markup are not looked at.
    void AWrappedTextNarrowerThanItsWidestWordIsSqueezed() {
        const QByteArray plain = R"(Item {
            Text { objectName: "t"; width: 20; wrapMode: Text.Wrap
                   text: "Hello wonderful world" } })";
        const QList<LayoutProblem> problems = SceneProblems(plain);
        QVERIFY2(HasProblem(problems, "squeezed", "t"),
                 qPrintable(Lines(problems)));
        const QByteArray rich = R"(Item {
            Text { objectName: "t"; width: 20; wrapMode: Text.Wrap
                   textFormat: Text.RichText
                   text: "<b>Hello</b> wonderful world" } })";
        const QList<LayoutProblem> found = SceneProblems(rich);
        QVERIFY2(!HasProblem(found, "squeezed", "t"), qPrintable(Lines(found)));
    }
};

QTEST_MAIN(LayoutCheckTest)
#include "layout_check_test.moc"
