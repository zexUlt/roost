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
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QQmlExtensionPlugin>
#include <QQmlProperty>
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
        return RowDetail(static_cast<int>(Ids().indexOf(id)));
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

    // `claude agents` lists the sessions of the fixture with these `blocked`
    // (the row of BETA: state blocked, status idle) and the rest as the
    // fixture has them, but BETA, which works when it is not among them. The
    // file is replaced whole.
    // Those of `ended` have no process: no `pid` and no `status`.
    bool ListBlocked(const QStringList& blocked,
                     const QStringList& ended = {}) const {
        QJsonArray rows;
        for (const QJsonValue& value :
             QJsonDocument::fromJson(
                 ReadFile(QStringLiteral(FIXTURES_DIR "/claude_agents.json")))
                 .array()) {
            QJsonObject row = value.toObject();
            if (blocked.contains(row.value("id").toString())) {
                row["state"] = "blocked";
                row["status"] = "idle";
            } else if (row.value("state") == "blocked") {
                row["state"] = "working";
                row["status"] = "busy";
            }
            if (ended.contains(row.value("id").toString())) {
                row.remove("pid");
                row.remove("status");
            }
            rows.append(row);
        }
        QSaveFile file(AgentsPath());
        return file.open(QIODevice::WriteOnly) &&
               file.write(QJsonDocument(rows).toJson()) > 0 && file.commit();
    }

    // The stamp roostd gave the session of the list when it began to wait.
    qint64 StampOf(const QString& id) {
        const int session = static_cast<int>(Ids().indexOf(id));
        return session < 0
                   ? 0
                   : Role(ViewRow(session), "waitingSince").toLongLong();
    }

    // The trap for a pick by the order of the source: DELTA, the last of it,
    // waits first, and BETA, which comes before it, waits after it. A case
    // that ends here with a failure is to return at once.
    void BootWithDeltaWaitingFirst() {
        Boot(4, FAKE_CLAUDE, false, [this] { return ListBlocked({DELTA}); });
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_VERIFY_WITH_TIMEOUT(StampOf(DELTA) > 0, TIMEOUT_MS);
        QVERIFY(ListBlocked({DELTA, BETA}));
        QTRY_VERIFY_WITH_TIMEOUT(StampOf(BETA) > 0, TIMEOUT_MS);
        QVERIFY(StampOf(BETA) > StampOf(DELTA));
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
        QCOMPARE(DetailOf(BETA), QString("waiting 12 min · /w/beta"));
        // The same words go to a screen reader.
        QCOMPARE(AccessibleNameOf(BETA).split(", ").mid(1, 2),
                 (QStringList{"waiting 12 min", "/work/beta"}));
        // Other states keep their word.
        QCOMPARE(DetailOf(ALPHA), QString("working · /w/alpha"));
        QCOMPARE(DetailOf(GAMMA), QString("done · /w/gamma"));

        PIN_LIST_CLOCK(BETA, 30'000);
        QCOMPARE(DetailOf(BETA), QString("waiting < 1 min · /w/beta"));
        PIN_LIST_CLOCK(BETA, 125 * MINUTE_MS);
        QCOMPARE(DetailOf(BETA), QString("waiting 2 h · /w/beta"));
        // A clock behind the stamp is under a minute, not negative.
        PIN_LIST_CLOCK(BETA, -5'000);
        QCOMPARE(DetailOf(BETA), QString("waiting < 1 min · /w/beta"));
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
        QCOMPARE(DetailOf(BETA), QString("waiting 12 min · /w/beta"));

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
        QCOMPARE(DetailOf(BETA), QString("waiting 12 min · /w/beta"));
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
        QCOMPARE(DetailOf(BETA), QString("waiting 3 min · /w/beta"));
    }

    // From the list, with ALPHA open: the key opens DELTA, which waits
    // longest though BETA, which waits too, comes first in the source, and the
    // keyboard goes to the terminal, as after Enter.
    void
    NextWaitingOpensTheSessionThatWaitsLongestAndGivesTheTerminalTheKeyboard() {
        FailOnWarnings();
        BootWithDeltaWaitingFirst();
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenRow(static_cast<int>(Ids().indexOf(ALPHA)));
        if (QTest::currentTestFailed()) {
            return;
        }
        QCOMPARE(SelectedId(), ALPHA);
        // The keyboard is in the list, so that only an activation can move it.
        BackToList();
        if (QTest::currentTestFailed()) {
            return;
        }
        PressNextWaiting();
        QTRY_COMPARE_WITH_TIMEOUT(SelectedId(), DELTA, TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Status(), QString("open"), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Terminal()->hasActiveFocus(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(ScreenNow().contains(Greeting(DELTA)),
                                 TIMEOUT_MS);
        QVERIFY(NoticeNow().isEmpty());
    }

    // The key again, from the terminal of the session it opened: the next one
    // that waits, round the queue (DELTA, BETA, DELTA).
    void NextWaitingAgainGoesToTheNextSessionThatWaitsRoundTheQueue() {
        FailOnWarnings();
        BootWithDeltaWaitingFirst();
        if (QTest::currentTestFailed()) {
            return;
        }
        for (const QString& expected : {DELTA, BETA, DELTA}) {
            PressNextWaiting();
            QTRY_COMPARE_WITH_TIMEOUT(SelectedId(), expected, TIMEOUT_MS);
            QTRY_VERIFY_WITH_TIMEOUT(Terminal()->hasActiveFocus(), TIMEOUT_MS);
            QTRY_VERIFY_WITH_TIMEOUT(ScreenNow().contains(Greeting(expected)),
                                     TIMEOUT_MS);
            QVERIFY(NoticeNow().isEmpty());
        }
    }

    // The process of DELTA, which waits longest, ends between two polls and
    // comes back, as when roost opens it: the live BETA and ALPHA go first,
    // DELTA after them, round after round, and its wait is not started anew.
    void NextWaitingKeepsARevivedSessionAfterTheLiveOnes() {
        FailOnWarnings();
        BootWithDeltaWaitingFirst();
        if (QTest::currentTestFailed()) {
            return;
        }
        const qint64 since = StampOf(DELTA);
        QVERIFY(ListBlocked({DELTA, BETA, ALPHA}, {DELTA}));
        QTRY_VERIFY_WITH_TIMEOUT(StampOf(ALPHA) > 0, TIMEOUT_MS);
        // The process is back. GAMMA marks the poll that saw it, and its drop
        // the one after: by then every row of the former has come.
        QVERIFY(ListBlocked({DELTA, BETA, ALPHA, GAMMA}));
        QTRY_VERIFY_WITH_TIMEOUT(StampOf(GAMMA) > 0, TIMEOUT_MS);
        QVERIFY(ListBlocked({DELTA, BETA, ALPHA}));
        QTRY_COMPARE_WITH_TIMEOUT(StampOf(GAMMA), qint64{0}, TIMEOUT_MS);
        QCOMPARE(StampOf(DELTA), since);
        for (const QString& expected :
             {BETA, ALPHA, DELTA, BETA, ALPHA, DELTA}) {
            PressNextWaiting();
            QTRY_COMPARE_WITH_TIMEOUT(SelectedId(), expected, TIMEOUT_MS);
            QTRY_VERIFY_WITH_TIMEOUT(Terminal()->hasActiveFocus(), TIMEOUT_MS);
        }
    }

    // DELTA, which waits longest, is archived: the key opens BETA.
    void NextWaitingSkipsAnArchivedSession() {
        FailOnWarnings();
        BootWithDeltaWaitingFirst();
        if (QTest::currentTestFailed()) {
            return;
        }
        QObject* model = PanelOf(LIST)->findChild<QObject*>("sessionsModel");
        QVERIFY(model != nullptr);
        QVERIFY(QMetaObject::invokeMethod(
            model, "setArchived",
            Q_ARG(QVariant,
                  QVariant(QVariantMap{{"agent", "claude"}, {"id", DELTA}})),
            Q_ARG(bool, true)));
        QTRY_COMPARE_WITH_TIMEOUT(Count(), 3, TIMEOUT_MS);
        PressNextWaiting();
        QTRY_COMPARE_WITH_TIMEOUT(SelectedId(), BETA, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Terminal()->hasActiveFocus(), TIMEOUT_MS);
    }

    // The list was reset and has not read the sessions again (roostd is gone),
    // but still holds those of before: the command is refused, it does not
    // open a session that may be gone, nor says that none waits.
    void NextWaitingIsRefusedWhileTheListWaitsForRoostd() {
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        StopDaemon();
        QTRY_COMPARE_WITH_TIMEOUT(ListStatusNow(), QString("Loading sessions…"),
                                  TIMEOUT_MS);
        WaitUntilSettled();
        const QFuture<rpc::Result> ran = Api_->Commands().RunByPerson(
            QStringLiteral("sessions.nextWaiting"));
        QTRY_VERIFY_WITH_TIMEOUT(ran.isFinished(), TIMEOUT_MS);
        QVERIFY(!ran.result().has_value());
        QVERIFY2(
            ran.result().error().Message.endsWith("the list is not loaded yet"),
            qPrintable(ran.result().error().Message));
        QVERIFY(SelectedId().isEmpty());
        QVERIFY(NoticeNow().isEmpty());
    }

    void TheOnlySessionThatWaitsIsTheOpenOneSoTheFooterSaysSo_data() {
        QTest::addColumn<bool>("dark");
        QTest::newRow("light") << false;
        QTest::newRow("dark") << true;
    }

    // BETA is the only one that waits and is open: the key keeps the keyboard
    // where it is and the footer says that no other session waits.
    void TheOnlySessionThatWaitsIsTheOpenOneSoTheFooterSaysSo() {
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
        PressNextWaiting();
        QTRY_COMPARE_WITH_TIMEOUT(SelectedId(), BETA, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Terminal()->hasActiveFocus(), TIMEOUT_MS);
        PressNextWaiting();
        QTRY_COMPARE_WITH_TIMEOUT(
            NoticeNow(), QString("No other session is waiting for you"),
            TIMEOUT_MS);
        QCOMPARE(SelectedId(), BETA);
        QVERIFY(Terminal()->hasActiveFocus());
        QVERIFY(SaveSnapshot(Window(), QString(dark ? "dark" : "light") +
                                           "-next-waiting-no-other"));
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
        QCOMPARE(DetailOf(BETA), QString("waiting 12 min · /w/beta"));
        QVERIFY(panel->setProperty("nowMs", 0.0));
        QVERIFY(QMetaObject::invokeMethod(timer, "triggered"));
        QTRY_VERIFY_WITH_TIMEOUT(panel->property("nowMs").toDouble() > 0,
                                 TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(
            DetailOf(BETA), QString("waiting < 1 min · /w/beta"), TIMEOUT_MS);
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
        QTRY_COMPARE_WITH_TIMEOUT(
            DetailOf(ALPHA), QString("waiting < 1 min · /w/alpha"), TIMEOUT_MS);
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
             {std::tuple{30'000LL, QString("waiting < 1 min · /w/beta"),
                         QString("under-a-minute")},
              std::tuple{12 * MINUTE_MS + 5'000,
                         QString("waiting 12 min · /w/beta"),
                         QString("minutes")},
              std::tuple{125 * MINUTE_MS, QString("waiting 2 h · /w/beta"),
                         QString("hours")}}) {
            PIN_LIST_CLOCK(BETA, afterMs);
            QCOMPARE(DetailOf(BETA), word);
            QVERIFY(SaveSnapshot(Window(), theme + "-" + step));
        }
    }

    void TheNarrowestListCutsTheFolderNotTheTime_data() {
        TheWaitingRowIsDrawnInTheLightAndTheDarkTheme_data();
    }

    // The narrowest list, a long folder and an unread session: the time stays
    // whole, the folder is shortened (and cut in the middle if still too long),
    // and the unread dot keeps clear of the line.
    void TheNarrowestListCutsTheFolderNotTheTime() {
        QFETCH(bool, dark);
        FailOnWarnings();
        std::optional<ScopedEnv> themeFile;
        if (dark) {
            QVERIFY(UseDarkTheme(themeFile));
        }
        const QString cwd =
            "/work/a-long-folder/of-the-monorepo/with/deep/nesting/beta";
        Boot(2, FAKE_CLAUDE, false, [this, &cwd] {
            QSaveFile agents(AgentsPath());
            QSaveFile document(Dir_->filePath("config/sessions.json"));
            const QJsonArray rows{QJsonObject{{"id", BETA},
                                              {"name", "Review the PR"},
                                              {"cwd", cwd},
                                              {"kind", "background"},
                                              {"state", "blocked"},
                                              {"status", "idle"}},
                                  QJsonObject{{"id", ALPHA},
                                              {"name", "Fix the flaky test"},
                                              {"cwd", cwd},
                                              {"kind", "background"},
                                              {"state", "working"},
                                              {"status", "busy"}}};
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
        PIN_LIST_CLOCK(BETA, 12 * MINUTE_MS + 5'000);
        QTRY_VERIFY_WITH_TIMEOUT(RowItem(0) != nullptr && RowItem(1) != nullptr,
                                 TIMEOUT_MS);
        QVERIFY(SaveSnapshot(Window(),
                             (dark ? "dark" : "light") + QString("-normal")));
        for (int i = 0; i < 30; ++i) {
            PressListCommand(Qt::Key_Comma);
        }
        QTRY_COMPARE_WITH_TIMEOUT(static_cast<int>(Slot(LIST)->width()),
                                  Slot(LIST)->property("minimumWidth").toInt(),
                                  TIMEOUT_MS);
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
        // The time is whole, and the folder is the short one.
        QCOMPARE(detail->property("text").toString(),
                 QString("waiting 12 min"));
        QQuickItem* path = row->findChild<QQuickItem*>("sessionDetailPath");
        QVERIFY(path != nullptr);
        QCOMPARE(path->property("text").toString(),
                 QString("/w/a/o/w/d/n/beta"));
        // Geometry: the word ends where the folder begins, and the whole line
        // is to the left of the dot.
        const qreal wordRight =
            detail->mapToItem(row, QPointF(detail->width(), 0)).x();
        const qreal pathLeft = path->mapToItem(row, QPointF(0, 0)).x();
        const qreal pathRight =
            path->mapToItem(row, QPointF(path->width(), 0)).x();
        QVERIFY(wordRight <= pathLeft);
        QVERIFY(pathRight <= dot->x());
        QVERIFY(SaveSnapshot(Window(),
                             (dark ? "dark" : "light") + QString("-narrow")));
        // The short form is not unique: hovering the folder tells the full one.
        QQmlProperty tip(path, "ToolTip.visible", qmlContext(path));
        QQmlProperty tipText(path, "ToolTip.text", qmlContext(path));
        QVERIFY(tip.isValid() && tipText.isValid());
        QVERIFY(!tip.read().toBool());
        const QPoint inside =
            path->mapToScene(QPointF(path->width() / 2, path->height() / 2))
                .toPoint();
        QTest::mouseMove(Window(), inside + QPoint(-3, 0));
        QTest::mouseMove(Window(), inside);
        QTRY_VERIFY_WITH_TIMEOUT(tip.read().toBool(), TIMEOUT_MS);
        QCOMPARE(tipText.read().toString(), cwd);
    }
};

QTEST_MAIN(SessionsWaitingTest)
#include "sessions_waiting_test.moc"
