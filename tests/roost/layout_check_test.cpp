// The check of the geometry of a window (tests/helpers/layout_check.hpp) at the
// widths it can have, on the settings window, with a release offered, and on
// the update strip of the main window.

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QQmlExtensionPlugin>
#include <QQuickItem>
#include <QQuickWindow>
#include <QTest>

#include <memory>
#include <optional>

#include "helpers/layout_check.hpp"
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

// Whether the line is about the update strip: its path has the strip in it.
bool IsAboutTheStrip(const QString& line) {
    return line.contains(QStringLiteral("updateStrip"));
}

}  // namespace

class LayoutCheckTest : public SessionsWindow {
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
    // with and at twice that; the problems of all of it.
    QStringList MainWindowProblems() {
        BootWithAnOffer();
        if (QTest::currentTestFailed()) {
            return {};
        }
        QQuickWindow* const main = Window();
        return SweepProblems(main, ALLOWED);
    }

    // The lines about the strip, or those about the rest of the window.
    static QStringList Matching(const QStringList& lines, bool strip) {
        QStringList chosen;
        for (const QString& line : lines) {
            if (IsAboutTheStrip(line) == strip) {
                chosen.append(line);
            }
        }
        return chosen;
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
        QStringList problems;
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
        QVERIFY2(problems.isEmpty(), qPrintable(problems.join(u'\n')));
    }

    // The update strip of the main window, with an offer, from its least width
    // up. Its status text, its buttons: none is out of the window or without a
    // width.
    void TheUpdateStripFitsAtEveryWidthOfTheMainWindow() {
        const QStringList problems = MainWindowProblems();
        if (QTest::currentTestFailed()) {
            return;
        }
        const QStringList strip = Matching(problems, true);
        const QString least =
            QStringLiteral(" w=%1:").arg(Window()->minimumWidth());
        QStringList atLeast;
        QStringList wider;
        for (const QString& line : strip) {
            (line.contains(least) ? atLeast : wider).append(line);
        }
        QVERIFY2(wider.isEmpty(), qPrintable(wider.join(u'\n')));
        // #682: at the least width the status text gets no width next to its
        // buttons, and the last of them is out of the window.
        QEXPECT_FAIL("", "#682: the update strip at the least width", Continue);
        QVERIFY2(atLeast.isEmpty(), qPrintable(atLeast.join(u'\n')));
    }

    // What the same sweep finds elsewhere in the main window.
    void TheRestOfTheMainWindowFitsAtEveryWidth() {
        const QStringList problems = MainWindowProblems();
        if (QTest::currentTestFailed()) {
            return;
        }
        const QStringList others = Matching(problems, false);
        QEXPECT_FAIL("",
                     "the terminal panel at the least width: its title has a "
                     "negative width and its status text is a few letters "
                     "wide",
                     Continue);
        QVERIFY2(others.isEmpty(), qPrintable(others.join(u'\n')));
    }
};

QTEST_MAIN(LayoutCheckTest)
#include "layout_check_test.moc"
