// The second line of a waiting row says for how long the session has waited
// (`waiting 12 min`). The window, the real roostd and the fake `claude` are
// helpers/sessions_window.hpp: BETA of claude_agents.json is `blocked`, and
// roostd stamps it with `waitingSince`. The minute clock of the panel is
// stopped and set by the test (PIN_LIST_CLOCK): no wait for the timer, no
// comparison with the machine clock.
//
// With ROOST_TEST_SNAPSHOTS set to a directory, the cases save pictures of the
// window there, for a person to look at.

#include <QDir>
#include <QFile>
#include <QFontMetricsF>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QQmlExtensionPlugin>
#include <QQuickItem>
#include <QSaveFile>
#include <QTest>

#include <optional>

#include "helpers/scoped_env.hpp"
#include "helpers/sessions_window.hpp"
#include "helpers/snapshot.hpp"

using namespace roost;
using namespace roost::testing;

// The static plugins of the modules Roost.Api and Roost.Shell, linked into this
// executable.
Q_IMPORT_QML_PLUGIN(Roost_ApiPlugin)
Q_IMPORT_QML_PLUGIN(Roost_ShellPlugin)

namespace {

constexpr qint64 MINUTE_MS = 60'000;

// The dark theme for the pictures: the test theme lays these tokens over the
// default ones.
const QByteArray DARK_THEME = R"({
    "windowBackground": "#11161c", "windowText": "#e6edf3",
    "controlBackground": "#1b222a", "inputBackground": "#151b22",
    "panelBackground": "#1a2129", "overlayBackground": "#f21a2129",
    "text": "#e6edf3", "textStrong": "#e6edf3",
    "textSecondary": "#a9b6c3", "textMuted": "#93a1b0",
    "accent": "#7fb0ff", "accentTint": "#1c2f4d",
    "selection": "#2a4a7a", "cursorFocused": "#1e2a3a",
    "cursorUnfocused": "#1a222b", "warning": "#e0b36a",
    "error": "#ff7b80", "attention": "#e0b36a", "canvas": "#11161c", "surface": "#1a2129",
    "line": "#2b3540", "selectedBackground": "#1c2f4d",
    "focus": "#7fb0ff", "primary": "#3d78d8",
    "primaryHover": "#4a86e8", "hoverBackground": "#212a34",
    "pressedBackground": "#2a3542", "codeBackground": "#232d38",
    "promptBackground": "#1c2f4d", "stateWorking": "#6fcf8a",
    "primaryText": "#ffffff", "terminalBackground": "#11161c",
    "terminalForeground": "#d6dde4"
})";

}  // namespace

class SessionsWaitingTest : public SessionsWindow {
    Q_OBJECT

private:
    QString DetailOf(const QString& id) {
        return RowText(static_cast<int>(Ids().indexOf(id)), "sessionDetail");
    }

    // The name a screen reader gets for the row.
    QString AccessibleNameOf(const QString& id) {
        QQuickItem* item = RowItem(static_cast<int>(Ids().indexOf(id)));
        QAccessibleInterface* accessible =
            item == nullptr ? nullptr
                            : QAccessible::queryAccessibleInterface(item);
        return accessible == nullptr ? QString()
                                     : accessible->text(QAccessible::Name);
    }

    // The dark theme, picked before the window boots.
    bool UseDarkTheme(std::optional<ScopedEnv>& themeFile) {
        QFile theme(Dir_->filePath("dark-theme.json"));
        if (!theme.open(QIODevice::WriteOnly) || theme.write(DARK_THEME) < 0) {
            return false;
        }
        theme.close();
        themeFile.emplace("ROOST_TEST_THEME_FILE",
                          Dir_->filePath("dark-theme.json").toUtf8());
        return true;
    }

    // The key of the command as a person presses it: Cmd+Shift+A on macOS and
    // Ctrl+Shift+A on Linux are the same Qt modifiers.
    void PressNextWaiting() {
        Press(Qt::Key_A, Qt::ControlModifier | Qt::ShiftModifier);
    }

    QString NoticeNow() {
        QQuickItem* notice =
            PanelOf(LIST)->findChild<QQuickItem*>("sessionsNotice");
        return notice != nullptr && notice->isVisible()
                   ? notice->property("text").toString()
                   : QString();
    }

private slots:
    void init() { Prepare(); }

    void cleanup() { Teardown(); }

    void AWaitingRowSaysHowLongItHasWaited() {
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        PIN_LIST_CLOCK(BETA, 12 * MINUTE_MS + 5'000);
        QCOMPARE(DetailOf(BETA), QString("waiting 12 min · /work/beta"));
        // The same words go to a screen reader.
        QCOMPARE(AccessibleNameOf(BETA).split(", ").mid(1, 2),
                 (QStringList{"waiting 12 min", "/work/beta"}));
        // Other states keep their word.
        QCOMPARE(DetailOf(ALPHA), QString("working · /work/alpha"));
        QCOMPARE(DetailOf(GAMMA), QString("done · /work/gamma"));

        PIN_LIST_CLOCK(BETA, 30'000);
        QCOMPARE(DetailOf(BETA), QString("waiting < 1 min · /work/beta"));
        PIN_LIST_CLOCK(BETA, 125 * MINUTE_MS);
        QCOMPARE(DetailOf(BETA), QString("waiting 2 h · /work/beta"));
        // A clock behind the stamp is under a minute, not negative.
        PIN_LIST_CLOCK(BETA, -5'000);
        QCOMPARE(DetailOf(BETA), QString("waiting < 1 min · /work/beta"));
    }

    void TheWaitSurvivesAWindowRestart() {
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        PIN_LIST_CLOCK(BETA, 12 * MINUTE_MS);
        const qint64 since =
            Role(ViewRow(static_cast<int>(Ids().indexOf(BETA))), "waitingSince")
                .toLongLong();
        QCOMPARE(DetailOf(BETA), QString("waiting 12 min · /work/beta"));

        CloseWindow();
        OpenWindow();
        if (QTest::currentTestFailed()) {
            return;
        }
        // roostd keeps the stamp: the new window reads the same one.
        PIN_LIST_CLOCK(BETA, 12 * MINUTE_MS);
        QCOMPARE(
            Role(ViewRow(static_cast<int>(Ids().indexOf(BETA))), "waitingSince")
                .toLongLong(),
            since);
        QCOMPARE(DetailOf(BETA), QString("waiting 12 min · /work/beta"));
    }

    // A session that asked a question in the terminal, with no hook installed:
    // the listing says `blocked`, `waiting` and `waitingFor: "input needed"`
    // (the AskUserQuestion of Claude 2.1.346, docs/prior-art.md).
    void ASessionAskingAQuestionInTheTerminalShowsTheTimeToo() {
        FailOnWarnings();
        Boot(1, FAKE_CLAUDE, false, [this] {
            QSaveFile file(AgentsPath());
            const QJsonArray rows{QJsonObject{{"id", BETA},
                                              {"name", "Review the PR"},
                                              {"cwd", "/work/beta"},
                                              {"kind", "background"},
                                              {"state", "blocked"},
                                              {"status", "waiting"},
                                              {"waitingFor", "input needed"}}};
            return file.open(QIODevice::WriteOnly) &&
                   file.write(QJsonDocument(rows).toJson()) > 0 &&
                   file.commit();
        });
        if (QTest::currentTestFailed()) {
            return;
        }
        PIN_LIST_CLOCK(BETA, 3 * MINUTE_MS);
        QCOMPARE(DetailOf(BETA), QString("waiting 3 min · /work/beta"));
    }

    // From the terminal of another session: the key opens BETA, the only one
    // that waits, and the keyboard is in the terminal, as after Enter.
    void NextWaitingOpensTheSessionThatWaitsAndGivesTheTerminalTheKeyboard() {
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenRow(0);
        if (QTest::currentTestFailed()) {
            return;
        }
        QCOMPARE(SelectedId(), ALPHA);
        PressNextWaiting();
        QTRY_COMPARE_WITH_TIMEOUT(SelectedId(), BETA, TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Status(), QString("open"), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Terminal()->hasActiveFocus(), TIMEOUT_MS);
        QVERIFY(NoticeNow().isEmpty());
    }

    // The same, from the palette (the id runs as Enter in the palette runs
    // it), with the list holding the keyboard.
    void NextWaitingFromThePaletteOpensItToo() {
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        const QFuture<rpc::Result> ran = Api_->Commands().RunByPerson(
            QStringLiteral("sessions.nextWaiting"));
        QTRY_VERIFY_WITH_TIMEOUT(ran.isFinished(), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(SelectedId(), BETA, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Terminal()->hasActiveFocus(), TIMEOUT_MS);
    }

    void WithNoSessionWaitingTheFooterSaysSoAndNothingOpens_data() {
        QTest::addColumn<bool>("dark");
        QTest::newRow("light") << false;
        QTest::newRow("dark") << true;
    }

    void WithNoSessionWaitingTheFooterSaysSoAndNothingOpens() {
        QFETCH(bool, dark);
        FailOnWarnings();
        std::optional<ScopedEnv> themeFile;
        if (dark) {
            QVERIFY(UseDarkTheme(themeFile));
        }
        Boot(1, FAKE_CLAUDE, false, [this] {
            QSaveFile file(AgentsPath());
            const QJsonArray rows{QJsonObject{{"id", ALPHA},
                                              {"name", "Fix the flaky test"},
                                              {"cwd", "/work/alpha"},
                                              {"kind", "background"},
                                              {"state", "working"},
                                              {"status", "busy"}}};
            return file.open(QIODevice::WriteOnly) &&
                   file.write(QJsonDocument(rows).toJson()) > 0 &&
                   file.commit();
        });
        if (QTest::currentTestFailed()) {
            return;
        }
        if (dark) {
            const QFuture<rpc::Result> set = Api_->Store().Set(
                QStringLiteral("settings"), QJsonObject{{"theme", "test"}});
            QTRY_VERIFY_WITH_TIMEOUT(set.isFinished(), TIMEOUT_MS);
        }
        const QString theme = dark ? "dark" : "light";
        PressNextWaiting();
        QTRY_COMPARE_WITH_TIMEOUT(
            NoticeNow(), QString("No session is waiting for you"), TIMEOUT_MS);
        QVERIFY(SelectedId().isEmpty());
        QVERIFY(ListView()->hasActiveFocus());
        QVERIFY(SaveSnapshot(Window(), theme + "-next-waiting-notice"));
        // The row of the palette, with its key.
        Press(Qt::Key_P, Qt::ControlModifier | Qt::ShiftModifier);
        QTRY_VERIFY_WITH_TIMEOUT(ThePaletteIsOpen(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(ThePaletteField()->hasActiveFocus(),
                                 TIMEOUT_MS);
        ThePaletteField()->setProperty("text", QStringLiteral(">longest"));
        QTRY_VERIFY_WITH_TIMEOUT(ThePalette()
                                         ->findChild<QQuickItem*>("paletteList")
                                         ->property("count")
                                         .toInt() > 0,
                                 TIMEOUT_MS);
        QVERIFY(SaveSnapshot(Window(), theme + "-next-waiting-palette"));
    }

    void TheMinuteTimerMovesTheClockOnceAMinute() {
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        QQuickItem* panel = PanelOf(LIST);
        QVERIFY(panel != nullptr);
        QObject* timer = panel->findChild<QObject*>("sessionsMinuteTimer");
        QVERIFY(timer != nullptr);
        QCOMPARE(timer->property("interval").toInt(), 60'000);
        QVERIFY(timer->property("repeat").toBool());
        QVERIFY(timer->property("running").toBool());

        // The shot of the timer moves the clock and the text follows.
        PIN_LIST_CLOCK(BETA, 12 * MINUTE_MS);
        QCOMPARE(DetailOf(BETA), QString("waiting 12 min · /work/beta"));
        QVERIFY(panel->setProperty("nowMs", 0.0));
        QVERIFY(QMetaObject::invokeMethod(timer, "triggered"));
        QTRY_VERIFY_WITH_TIMEOUT(panel->property("nowMs").toDouble() > 0,
                                 TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(DetailOf(BETA),
                                  QString("waiting < 1 min · /work/beta"),
                                  TIMEOUT_MS);
    }

    // The wait starts from its stamp, not from the phase of the minute timer:
    // a session that begins to wait moves the clock to now.
    void ANewStampMovesTheClockToNow() {
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        QQuickItem* panel = PanelOf(LIST);
        QVERIFY(panel != nullptr);
        QObject* timer = panel->findChild<QObject*>("sessionsMinuteTimer");
        QVERIFY(timer != nullptr);
        QVERIFY(timer->setProperty("running", false));
        QVERIFY(panel->setProperty("nowMs", 0.0));
        // ALPHA begins to wait: roostd stamps it.
        QSaveFile file(AgentsPath());
        QJsonArray rows;
        for (const auto& [id, cwd, state] :
             {std::tuple{ALPHA, "/work/alpha", "blocked"},
              std::tuple{BETA, "/work/beta", "blocked"}}) {
            rows.append(QJsonObject{{"id", id},
                                    {"cwd", cwd},
                                    {"kind", "background"},
                                    {"state", state}});
        }
        QVERIFY(file.open(QIODevice::WriteOnly));
        QVERIFY(file.write(QJsonDocument(rows).toJson()) > 0);
        QVERIFY(file.commit());
        QTRY_VERIFY_WITH_TIMEOUT(
            Role(ViewRow(static_cast<int>(Ids().indexOf(ALPHA))),
                 "waitingSince")
                    .toLongLong() > 0,
            TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(panel->property("nowMs").toDouble() > 0,
                                 TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(DetailOf(ALPHA),
                                  QString("waiting < 1 min · /work/alpha"),
                                  TIMEOUT_MS);
    }

    void TheWaitingRowIsDrawnInTheLightAndTheDarkTheme_data() {
        QTest::addColumn<bool>("dark");
        QTest::newRow("light") << false;
        QTest::newRow("dark") << true;
    }

    // The three words of the line, for a person to look at
    // (ROOST_TEST_SNAPSHOTS names the directory).
    void TheWaitingRowIsDrawnInTheLightAndTheDarkTheme() {
        QFETCH(bool, dark);
        FailOnWarnings();
        std::optional<ScopedEnv> themeFile;
        if (dark) {
            QVERIFY(UseDarkTheme(themeFile));
        }
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        if (dark) {
            const QFuture<rpc::Result> set = Api_->Store().Set(
                QStringLiteral("settings"), QJsonObject{{"theme", "test"}});
            QTRY_VERIFY_WITH_TIMEOUT(set.isFinished(), TIMEOUT_MS);
        }
        const QString theme = dark ? "dark" : "light";
        for (const auto& [afterMs, word, step] :
             {std::tuple{30'000LL, QString("waiting < 1 min · /work/beta"),
                         QString("under-a-minute")},
              std::tuple{12 * MINUTE_MS + 5'000,
                         QString("waiting 12 min · /work/beta"),
                         QString("minutes")},
              std::tuple{125 * MINUTE_MS, QString("waiting 2 h · /work/beta"),
                         QString("hours")}}) {
            PIN_LIST_CLOCK(BETA, afterMs);
            QCOMPARE(DetailOf(BETA), word);
            QVERIFY(SaveSnapshot(Window(), theme + "-" + step));
        }
    }

    void TheNarrowestListCutsTheFolderNotTheTime_data() {
        TheWaitingRowIsDrawnInTheLightAndTheDarkTheme_data();
    }

    // The narrowest list, a long folder and an unread session: the cut is in
    // the folder, `12 min` stays whole, and the unread dot keeps clear of the
    // line.
    void TheNarrowestListCutsTheFolderNotTheTime() {
        QFETCH(bool, dark);
        FailOnWarnings();
        std::optional<ScopedEnv> themeFile;
        if (dark) {
            QVERIFY(UseDarkTheme(themeFile));
        }
        const QString cwd =
            "/work/a-long-folder/of-the-monorepo/with/deep/nesting/beta";
        Boot(1, FAKE_CLAUDE, false, [this, &cwd] {
            QSaveFile agents(AgentsPath());
            QSaveFile document(Dir_->filePath("config/sessions.json"));
            const QJsonArray rows{QJsonObject{{"id", BETA},
                                              {"name", "Review the PR"},
                                              {"cwd", cwd},
                                              {"kind", "background"},
                                              {"state", "blocked"},
                                              {"status", "idle"}}};
            return QDir().mkpath(Dir_->filePath("config")) &&
                   agents.open(QIODevice::WriteOnly) &&
                   agents.write(QJsonDocument(rows).toJson()) > 0 &&
                   agents.commit() && document.open(QIODevice::WriteOnly) &&
                   document.write(
                       QJsonDocument(
                           QJsonObject{
                               {"version", 1},
                               {"unread", QJsonArray{"claude/" + BETA}}})
                           .toJson()) > 0 &&
                   document.commit();
        });
        if (QTest::currentTestFailed()) {
            return;
        }
        if (dark) {
            const QFuture<rpc::Result> set = Api_->Store().Set(
                QStringLiteral("settings"), QJsonObject{{"theme", "test"}});
            QTRY_VERIFY_WITH_TIMEOUT(set.isFinished(), TIMEOUT_MS);
        }
        for (int i = 0; i < 30; ++i) {
            PressListCommand(Qt::Key_Comma);
        }
        QTRY_COMPARE_WITH_TIMEOUT(static_cast<int>(Slot(LIST)->width()),
                                  Slot(LIST)->property("minimumWidth").toInt(),
                                  TIMEOUT_MS);
        PIN_LIST_CLOCK(BETA, 12 * MINUTE_MS + 5'000);
        QQuickItem* row = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT(
            (row = RowItem(static_cast<int>(Ids().indexOf(BETA)))) != nullptr,
            TIMEOUT_MS);
        if (row == nullptr) {
            return;
        }
        QQuickItem* detail = row->findChild<QQuickItem*>("sessionDetail");
        QQuickItem* dot = row->findChild<QQuickItem*>("unreadDot");
        QVERIFY(detail != nullptr && dot != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(dot->isVisible() && detail->width() > 0,
                                 TIMEOUT_MS);
        QVERIFY(detail->property("truncated").toBool());
        // What the label shows: the time is in it whole.
        const QString shown =
            QFontMetricsF(detail->property("font").value<QFont>())
                .elidedText(detail->property("text").toString(),
                            static_cast<Qt::TextElideMode>(
                                detail->property("elide").toInt()),
                            detail->width());
        QVERIFY2(shown.startsWith("waiting 12 min"), qPrintable(shown));
        // The dot is to the right of the line.
        QVERIFY(detail->mapToItem(row, QPointF(detail->width(), 0)).x() <=
                dot->x());
        QVERIFY(SaveSnapshot(Window(),
                             (dark ? "dark" : "light") + QString("-narrow")));
    }
};

QTEST_MAIN(SessionsWaitingTest)
#include "sessions_waiting_test.moc"
