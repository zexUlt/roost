// The signs of a row of the sessions panel (design.md §18): open,
// cursor, unread, waiting and "chat loaded" are independent and combine on one
// row. The window, the daemon and the fake `claude` are
// helpers/sessions_window.hpp; the panel and the model are the real ones, and
// what is checked is the items of the row's delegate. The loaded chats come
// from the agent `fixchat` (helpers/chat_fixture.hpp), whose backend answers
// `fixchat.chat.loaded` as the case says, and from events the test publishes.
//
// With ROOST_TEST_SNAPSHOTS set to a directory, the cases save a picture of the
// window there, for a person to look at.

#include <QColor>
#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QQmlContext>
#include <QQmlExtensionPlugin>
#include <QQmlProperty>
#include <QQuickItem>
#include <QQuickItemGrabResult>
#include <QSaveFile>
#include <QSignalSpy>
#include <QTest>

#include <functional>
#include <optional>

#include "helpers/chat_fixture.hpp"
#include "helpers/scoped_env.hpp"
#include "helpers/sessions_window.hpp"
#include "helpers/snapshot.hpp"
#include "qml_api/roost_singleton.hpp"
#include "qml_api/theme.hpp"

using namespace roost;
using namespace roost::testing;

// The static plugins of the modules Roost.Api and Roost.Shell, linked into this
// executable.
Q_IMPORT_QML_PLUGIN(Roost_ApiPlugin)
Q_IMPORT_QML_PLUGIN(Roost_ShellPlugin)

namespace {

const QString C1 = "c1";
const QString C2 = "c2";

// The dark theme for the pictures, laid over the default tokens.
const QByteArray DARK_THEME = R"({
    "windowBackground": "#11161c", "windowText": "#e6edf3",
    "controlBackground": "#1b222a", "inputBackground": "#151b22",
    "panelBackground": "#1a2129", "text": "#e6edf3",
    "textStrong": "#e6edf3", "textSecondary": "#a9b6c3",
    "textMuted": "#93a1b0", "accent": "#7fb0ff", "attention": "#e0b36a",
    "canvas": "#11161c", "surface": "#1a2129", "line": "#2b3540",
    "selectedBackground": "#1c2f4d", "cursorFocused": "#1e2a3a",
    "cursorUnfocused": "#1a222b", "focus": "#7fb0ff",
    "hoverBackground": "#212a34", "terminalBackground": "#11161c",
    "terminalForeground": "#d6dde4"
})";

}  // namespace

class SessionsSignsTest : public SessionsWindow {
    Q_OBJECT

private:
    // The document `sessions` as the daemon finds it at the start.
    bool Seed(const QJsonObject& document) {
        if (!QDir().mkpath(Dir_->filePath("config"))) {
            return false;
        }
        QSaveFile file(Dir_->filePath("config/sessions.json"));
        return file.open(QIODevice::WriteOnly) &&
               file.write(QJsonDocument(document).toJson()) >= 0 &&
               file.commit();
    }

    // BETA waits (the fake claude says `blocked`) and is unread, in a
    // category with a colour of its own; ALPHA works; GAMMA and DELTA are done.
    void BootWithUnreadBeta() {
        QVERIFY(Seed(
            QJsonObject{{"version", 1},
                        {"unread", QJsonArray{"claude/" + BETA}},
                        {"categories", QJsonObject{{"claude/" + BETA, "Ops"}}},
                        {"colors", QJsonObject{{"Ops", 2}}}}));
        Boot();
    }

    int Number(const QString& id) {
        return static_cast<int>(Ids().indexOf(id));
    }

    // The delegate of the session, made.
    QQuickItem* Row(const QString& id) {
        QQuickItem* item = nullptr;
        WaitFor([&] {
            item = RowItem(Number(id));
            return item != nullptr;
        });
        return item;
    }

    static bool WaitFor(const std::function<bool()>& predicate) {
        return QTest::qWaitFor(predicate, TIMEOUT_MS);
    }

    // The Item of the row's delegate with the object name.
    static QQuickItem* In(QQuickItem* row, const char* name) {
        return row->findChild<QQuickItem*>(name);
    }

    // The row draws each sign with an item of its own.
    static bool HasParts(QQuickItem* row) {
        for (const char* name :
             {"openBar", "rowBackground", "cursorRing", "unreadDot",
              "sessionTitle", "sessionDetail"}) {
            if (row == nullptr || In(row, name) == nullptr) {
                return false;
            }
        }
        return true;
    }

    static QColor ColorOf(const QObject* item) {
        return item->property("color").value<QColor>();
    }

    // Waits until the list has the keyboard, or has not.
    void WaitForListFocus(bool focused) {
        QTRY_COMPARE_WITH_TIMEOUT(ListView()->hasActiveFocus(), focused,
                                  TIMEOUT_MS);
    }

    // Saves a picture of the window as <case>-<step>.png when asked to.
    void Snapshot(const QString& step) {
        const QString directory = qEnvironmentVariable("ROOST_TEST_SNAPSHOTS");
        if (directory.isEmpty()) {
            return;
        }
        QVERIFY(QDir().mkpath(directory));
        const QString name =
            QStringLiteral("%1-%2.png")
                .arg(QString::fromLatin1(QTest::currentTestFunction()), step);
        // The content item, not the window: grabWindow distorts the terminal
        // in the offscreen platform.
        QSharedPointer<QQuickItemGrabResult> result =
            Window()->contentItem()->grabToImage();
        QVERIFY(!result.isNull());
        QSignalSpy ready(result.data(), &QQuickItemGrabResult::ready);
        QVERIFY(ready.wait(TIMEOUT_MS) || !ready.isEmpty());
        QVERIFY(result->saveToFile(QDir(directory).filePath(name)));
    }

    QString FixDir() const { return Dir_->filePath("plugins/fixchat"); }

    // The claude sessions of BootWithUnreadBeta and two of `fixchat`, whose
    // chat.loaded answers `loaded` (`command` false: it has no such command).
    void BootLoaded(const QJsonObject& loaded, bool command = true) {
        QVERIFY(Seed(
            QJsonObject{{"version", 1},
                        {"unread", QJsonArray{"claude/" + BETA}},
                        {"categories", QJsonObject{{"claude/" + BETA, "Ops"}}},
                        {"colors", QJsonObject{{"Ops", 2}}}}));
        Boot(6, FAKE_CLAUDE, false, [this, &loaded, command] {
            return WriteChatAgent(FixDir(), "fixchat", {C1, C2}, true, "/",
                                  command) &&
                   WriteChatAnswers(FixDir(), {{"loaded", loaded}});
        });
        if (QTest::currentTestFailed()) {
            return;
        }
        // The panel has subscribed: what the test publishes reaches it.
        WaitForEffects();
    }

    static QJsonObject Sessions(const QStringList& ids) {
        return {{"sessions", QJsonArray::fromStringList(ids)}};
    }

    // `<agent>.chat.loaded` on the bus: what a backend publishes, sent by the
    // test's own connection (a backend may publish only under its own id).
    bool Publish(const QString& agent, const QStringList& ids) {
        const QFuture<rpc::Result> sent =
            Api_->Bus().Publish(agent + ".chat.loaded", Sessions(ids));
        return WaitFor([&] { return sent.isFinished(); }) &&
               sent.result().has_value();
    }

    // What roostd publishes when the adapter of `agent` runs again.
    bool Restarted(const QString& agent) {
        const QFuture<rpc::Result> sent = Api_->Bus().Publish(
            "session.adapterStarted",
            QJsonObject{{"plugin", agent}, {"agents", QJsonArray{agent}}});
        return WaitFor([&] { return sent.isFinished(); }) &&
               sent.result().has_value();
    }

    // A command behind the ones of the panel on its connection.
    void Barrier() {
        const QFuture<rpc::Result> run =
            Api_->Commands().Run("fixture.echo", QJsonValue());
        QTRY_VERIFY_WITH_TIMEOUT(run.isFinished(), TIMEOUT_MS);
    }

    bool Marked(const QString& id) {
        QQuickItem* row = Row(id);
        return row != nullptr && In(row, "loadedMark") != nullptr &&
               In(row, "loadedMark")->isVisible();
    }

    static QString SpokenName(QQuickItem* row) {
        return QQmlProperty::read(row, "Accessible.name", qmlContext(row))
            .toString();
    }

    static QRectF RectIn(const QQuickItem* item, const QQuickItem* row) {
        return item->mapRectToItem(row, item->boundingRect());
    }

    // The mark of the row is under the icon of the agent, inside the row, and
    // meets nothing else that is drawn.
    void CheckPlace(const QString& id) {
        QQuickItem* row = Row(id);
        QVERIFY(row != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(Marked(id), TIMEOUT_MS);
        QQuickItem* mark = In(row, "loadedMark");
        QQuickItem* icon = In(row, "agentIcon");
        QTRY_COMPARE_WITH_TIMEOUT(RectIn(mark, row).top(),
                                  RectIn(icon, row).bottom() + 2, TIMEOUT_MS);
        const QRectF rect = RectIn(mark, row);
        QCOMPARE(rect.size(), QSizeF(12, 12));
        QCOMPARE(rect.center().x(), RectIn(icon, row).center().x());
        QVERIFY2(row->boundingRect().contains(rect),
                 qPrintable(QString("mark ends at %1, row is %2 high")
                                .arg(rect.bottom())
                                .arg(row->height())));
        for (const char* name :
             {"agentIcon", "sessionTitle", "sessionDetail", "sessionDetailPath",
              "unreadDot", "sessionActions", "openBar"}) {
            const QQuickItem* other = In(row, name);
            if (other != nullptr && other->isVisible()) {
                QVERIFY2(!rect.intersects(RectIn(other, row)), name);
            }
        }
        QVERIFY(!In(row, "sessionDetail")->property("truncated").toBool());
    }

private slots:
    void init() { Prepare(); }

    void cleanup() { Teardown(); }

    // The four signs are independent in the row's delegate: one row is open,
    // under the cursor of the focused list, unread and waiting, and each sign
    // is drawn by its own item; the rows with no sign draw none. The model
    // never produces the open and unread state (see below), so the case sets
    // it directly on the panel: what it proves is the delegate, not the model.
    void TheFourSignsAreIndependentInTheDelegate() {
        FailOnWarnings();
        BootWithUnreadBeta();
        if (QTest::currentTestFailed()) {
            return;
        }
        const Theme* theme = Singleton_->theme();
        // The model never shows the open session as unread (ListState:
        // IsShownUnread), so the two signs meet only when the panel's
        // `selected` is set without the model's `opened` following it, which
        // `restored` = false does. The list keeps the keyboard.
        for (int step = 0; step < Count() && CursorId() != BETA; ++step) {
            const QString previous = CursorId();
            Press(Qt::Key_Down);
            QTRY_VERIFY_WITH_TIMEOUT(CursorId() != previous, TIMEOUT_MS);
        }
        QQuickItem* const panel = PanelOf(LIST);
        QVERIFY(panel->setProperty("restored", false));
        QVERIFY(panel->setProperty(
            "selected", QVariantMap{{"agent", "claude"}, {"id", BETA}}));
        QVERIFY(ListView()->hasActiveFocus());
        QCOMPARE(CursorId(), BETA);
        QQuickItem* row = Row(BETA);
        QVERIFY(HasParts(row));
        QTRY_VERIFY_WITH_TIMEOUT(row->property("isOpen").toBool(), TIMEOUT_MS);

        // Open: the ground, the bar, the title in the accent colour.
        QVERIFY(row->property("isOpen").toBool());
        QVERIFY(In(row, "openBar")->isVisible());
        QCOMPARE(ColorOf(In(row, "openBar")), theme->accent());
        QCOMPARE(In(row, "openBar")->width(), 3.0);
        QCOMPARE(ColorOf(In(row, "rowBackground")),
                 theme->selectedBackground());
        QCOMPARE(ColorOf(In(row, "sessionTitle")), theme->accent());
        QCOMPARE(
            In(row, "sessionTitle")->property("font").value<QFont>().weight(),
            QFont::DemiBold);
        // Cursor: the ring of the focus inside the row; the bar is beside it.
        QVERIFY(row->property("isCursor").toBool());
        QQuickItem* ring = In(row, "cursorRing");
        QVERIFY(ring->isVisible());
        QCOMPARE(ring->property("border").value<QObject*>()->property("width"),
                 QVariant(theme->cursorRingWidth()));
        QCOMPARE(ring->property("border").value<QObject*>()->property("color"),
                 QVariant(theme->focus()));
        QCOMPARE(In(row, "openBar")->x(), 4.0);
        // Unread: a dot of 6 px at the right edge.
        QVERIFY(row->property("isUnread").toBool());
        QQuickItem* dot = In(row, "unreadDot");
        QVERIFY(dot->isVisible());
        QCOMPARE(dot->width(), 6.0);
        QCOMPARE(dot->height(), 6.0);
        QCOMPARE(ColorOf(dot), theme->accent());
        QVERIFY(dot->x() + dot->width() <= row->width());
        QVERIFY(dot->x() > row->width() / 2);
        // Waiting: the second line in the colour of attention.
        QVERIFY(row->property("isWaiting").toBool());
        QCOMPARE(ColorOf(In(row, "sessionDetail")), theme->attention());
        QVERIFY(In(row, "sessionDetail")
                    ->property("text")
                    .toString()
                    .startsWith("waiting"));
        Snapshot("1-focused");

        // A row with none of the signs draws none of them.
        QQuickItem* plain = Row(GAMMA);
        QVERIFY(HasParts(plain));
        QVERIFY(!In(plain, "openBar")->isVisible());
        QVERIFY(!In(plain, "cursorRing")->isVisible());
        QVERIFY(!In(plain, "unreadDot")->isVisible());
        QCOMPARE(ColorOf(In(plain, "rowBackground")).alpha(), 0);
        QCOMPARE(ColorOf(In(plain, "sessionTitle")), theme->text());
        QCOMPARE(ColorOf(In(plain, "sessionDetail")), theme->textSecondary());

        // The same row with the keyboard in the terminal: no ring, the rest
        // stays.
        Terminal()->forceActiveFocus();
        WaitForListFocus(false);
        QVERIFY(!In(row, "cursorRing")->isVisible());
        QVERIFY(In(row, "openBar")->isVisible());
        QVERIFY(In(row, "unreadDot")->isVisible());
        QCOMPARE(ColorOf(In(row, "rowBackground")),
                 theme->selectedBackground());
        QCOMPARE(ColorOf(In(row, "sessionDetail")), theme->attention());
        // The bar steps aside for the ring only while the ring is drawn.
        QCOMPARE(In(row, "openBar")->x(), 1.0);
        Snapshot("2-unfocused");
    }

    // The list loses the keyboard: the ring goes, the open row keeps its
    // ground, and a row under the cursor that is not open has the ground of
    // an unfocused cursor.
    void TheRingIsDrawnOnlyWhileTheListHasTheKeyboard() {
        FailOnWarnings();
        BootWithUnreadBeta();
        if (QTest::currentTestFailed()) {
            return;
        }
        const Theme* theme = Singleton_->theme();
        OpenRow(Number(BETA));
        // The keyboard is in the terminal.
        WaitForListFocus(false);
        QQuickItem* row = Row(BETA);
        QVERIFY(HasParts(row));
        QVERIFY(row->property("isCursor").toBool());
        QVERIFY(!In(row, "cursorRing")->isVisible());
        QVERIFY(In(row, "openBar")->isVisible());
        QCOMPARE(In(row, "openBar")->x(), 1.0);
        QCOMPARE(ColorOf(In(row, "rowBackground")),
                 theme->selectedBackground());
        // An open session is not unread.
        QVERIFY(!In(row, "unreadDot")->isVisible());
        Snapshot("1-unfocused");

        BackToList();
        QVERIFY(In(row, "cursorRing")->isVisible());
        QCOMPARE(In(row, "openBar")->x(), 4.0);

        // The cursor leaves the open row to a row that is not open.
        const int beta = Number(BETA);
        Press(Qt::Key_Down);
        QTRY_VERIFY_WITH_TIMEOUT(Cursor() != beta, TIMEOUT_MS);
        QQuickItem* other = Row(CursorId());
        QVERIFY(HasParts(other));
        QVERIFY(In(other, "cursorRing")->isVisible());
        QCOMPARE(ColorOf(In(other, "rowBackground")), theme->cursorFocused());
        QVERIFY(!In(row, "cursorRing")->isVisible());
        QVERIFY(In(row, "openBar")->isVisible());
        QCOMPARE(In(row, "openBar")->x(), 1.0);
        Snapshot("2-cursor-away");

        Terminal()->forceActiveFocus();
        WaitForListFocus(false);
        QVERIFY(!In(other, "cursorRing")->isVisible());
        QCOMPARE(ColorOf(In(other, "rowBackground")), theme->cursorUnfocused());
        Snapshot("3-cursor-away-unfocused");
    }

    void OnlyTheSessionsOfTheSetHaveTheMarkAndItsTexts() {
        FailOnWarnings();
        BootLoaded({{"result", Sessions({C1})}});
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_VERIFY_WITH_TIMEOUT(Marked(C1), TIMEOUT_MS);
        QVERIFY(!Marked(C2));
        QVERIFY(Publish("claude", {BETA}));
        QTRY_VERIFY_WITH_TIMEOUT(Marked(BETA), TIMEOUT_MS);
        QVERIFY(!Marked(ALPHA));
        QVERIFY(SpokenName(Row(BETA)).endsWith("unread, chat loaded"));
        QVERIFY(!SpokenName(Row(ALPHA)).contains("chat loaded"));
        QQuickItem* mark = In(Row(BETA), "loadedMark");
        QCOMPARE(QQmlProperty::read(mark, "ToolTip.text", qmlContext(mark))
                     .toString(),
                 QString("Chat is loaded and opens at once"));
        QVERIFY(Publish("claude", {ALPHA}));
        QTRY_VERIFY_WITH_TIMEOUT(Marked(ALPHA) && !Marked(BETA), TIMEOUT_MS);
        // The set of one agent says nothing of the other.
        QVERIFY(Marked(C1));
    }

    void TheMarkHasItsOwnPlaceWithEverySignOfTheRow_data() {
        QTest::addColumn<bool>("dark");
        QTest::newRow("light") << false;
        QTest::newRow("dark") << true;
    }

    void TheMarkHasItsOwnPlaceWithEverySignOfTheRow() {
        QFETCH(bool, dark);
        const QString tag = QString::fromLatin1(QTest::currentDataTag());
        std::optional<ScopedEnv> themeFile;
        if (dark) {
            QFile theme(Dir_->filePath("dark-theme.json"));
            QVERIFY(theme.open(QIODevice::WriteOnly));
            theme.write(DARK_THEME);
            theme.close();
            themeFile.emplace("ROOST_TEST_THEME_FILE",
                              Dir_->filePath("dark-theme.json").toUtf8());
        }
        FailOnWarnings();
        BootLoaded({{"result", Sessions({C1})}});
        if (QTest::currentTestFailed()) {
            return;
        }
        const auto settings = [&](int fontSize) {
            QJsonObject document;
            if (dark) {
                document["theme"] = "test";
            }
            if (fontSize > 0) {
                document["uiFontSize"] = fontSize;
            }
            const QFuture<rpc::Result> set =
                Api_->Store().Set(QStringLiteral("settings"), document);
            QTRY_VERIFY_WITH_TIMEOUT(set.isFinished(), TIMEOUT_MS);
        };
        settings(0);
        // Open, under the cursor, unread and waiting at once: `selected` is
        // set without the model's `opened`, as in the case above.
        for (int step = 0; step < Count() && CursorId() != BETA; ++step) {
            const QString previous = CursorId();
            Press(Qt::Key_Down);
            QTRY_VERIFY_WITH_TIMEOUT(CursorId() != previous, TIMEOUT_MS);
        }
        QQuickItem* const panel = PanelOf(LIST);
        QVERIFY(panel->setProperty("restored", false));
        QVERIFY(panel->setProperty(
            "selected", QVariantMap{{"agent", "claude"}, {"id", BETA}}));
        QVERIFY(Publish("claude", {ALPHA, BETA}));
        QQuickItem* row = Row(BETA);
        QVERIFY(row != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(row->property("isOpen").toBool(), TIMEOUT_MS);
        QVERIFY(row->property("isUnread").toBool());
        QVERIFY(row->property("isCursor").toBool());
        QVERIFY(row->property("isWaiting").toBool());
        CheckPlace(BETA);
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(In(row, "unreadDot")->isVisible());
        QCOMPARE(ColorOf(In(row, "loadedMark")),
                 Singleton_->theme()->textSecondary());
        QVERIFY(SaveSnapshot(Window(), tag + "-normal"));

        const qreal font = Singleton_->theme()->property("fontScale").toReal();
        settings(20);
        QTRY_VERIFY_WITH_TIMEOUT(
            Singleton_->theme()->property("fontScale").toReal() > font,
            TIMEOUT_MS);
        CheckPlace(BETA);
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(SaveSnapshot(Window(), tag + "-large"));

        for (int i = 0; i < 30; ++i) {
            PressListCommand(Qt::Key_Comma);
        }
        // The least width, which grows with the font.
        QTRY_COMPARE_WITH_TIMEOUT(static_cast<int>(Slot(LIST)->width()),
                                  Slot(LIST)->property("minimumWidth").toInt(),
                                  TIMEOUT_MS);
        CheckPlace(BETA);
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(SaveSnapshot(Window(), tag + "-large-narrow"));

        settings(0);
        QTRY_COMPARE_WITH_TIMEOUT(
            Singleton_->theme()->property("fontScale").toReal(), font,
            TIMEOUT_MS);
        // The list kept the width of the large font: down to the least one of
        // this font.
        for (int i = 0; i < 30; ++i) {
            PressListCommand(Qt::Key_Comma);
        }
        QTRY_COMPARE_WITH_TIMEOUT(static_cast<int>(Slot(LIST)->width()),
                                  Slot(LIST)->property("minimumWidth").toInt(),
                                  TIMEOUT_MS);
        CheckPlace(BETA);
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(SaveSnapshot(Window(), tag + "-narrow"));

        const qreal height = Row(ALPHA)->height();
        PressListCommand(Qt::Key_M);
        QTRY_VERIFY_WITH_TIMEOUT(Row(ALPHA)->height() < height, TIMEOUT_MS);
        CheckPlace(BETA);
        if (QTest::currentTestFailed()) {
            return;
        }
        // No room for it in a row of one line, but the name still says it.
        QVERIFY(!Marked(ALPHA));
        QVERIFY(SpokenName(Row(ALPHA)).endsWith("chat loaded"));
        QVERIFY(SaveSnapshot(Window(), tag + "-compact"));
    }

    void AClickOnTheMarkOpensTheSession() {
        FailOnWarnings();
        BootLoaded({{"result", Sessions({})}});
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(Publish("claude", {ALPHA}));
        QTRY_VERIFY_WITH_TIMEOUT(Marked(ALPHA), TIMEOUT_MS);
        WaitUntilSettled();
        QVERIFY(SelectedId() != ALPHA);
        QQuickItem* mark = In(Row(ALPHA), "loadedMark");
        QTest::mouseClick(
            Window(), Qt::LeftButton, Qt::NoModifier,
            mark->mapToScene(mark->boundingRect().center()).toPoint());
        QTRY_COMPARE_WITH_TIMEOUT(SelectedId(), ALPHA, TIMEOUT_MS);
    }

    void AnEventThatComesBeforeTheAnswerWins() {
        FailOnWarnings();
        BootLoaded({{"publish", QJsonObject{{"name", "fixchat.chat.loaded"},
                                            {"payload", Sessions({C2})}}},
                    {"result", Sessions({C1})}});
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_VERIFY_WITH_TIMEOUT(Marked(C2), TIMEOUT_MS);
        Barrier();
        QVERIFY(Marked(C2));
        QVERIFY(!Marked(C1));
    }

    void ANewAdapterAndANewDaemonAreAskedAgain() {
        BootLoaded({{"result", Sessions({C1})}});
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_VERIFY_WITH_TIMEOUT(Marked(C1), TIMEOUT_MS);
        // The answer of the new adapter is held: no old mark is kept meanwhile.
        const QString gate = Dir_->filePath("loaded.go");
        QVERIFY(WriteChatAnswers(
            FixDir(), {{"loaded", QJsonObject{{"holdUntilFile", gate},
                                              {"result", Sessions({C2})}}}}));
        const qsizetype asked = ChatCalls(FixDir(), "loaded").size();
        const QFuture<rpc::Result> crash =
            Api_->Commands().Run("fixture.crash", QJsonValue());
        QTRY_VERIFY_WITH_TIMEOUT(ChatCalls(FixDir(), "loaded").size() > asked,
                                 TIMEOUT_MS);
        QVERIFY(!Marked(C1));
        QFile release(gate);
        QVERIFY(release.open(QIODevice::WriteOnly));
        release.close();
        QTRY_VERIFY_WITH_TIMEOUT(Marked(C2), TIMEOUT_MS);
        QVERIFY(!Marked(C1));

        QVERIFY(WriteChatAnswers(
            FixDir(), {{"loaded", QJsonObject{{"result", Sessions({C1})}}}}));
        StopDaemon();
        QTRY_VERIFY_WITH_TIMEOUT(!Marked(C2), TIMEOUT_MS);
        QVERIFY(StartDaemon());
        QTRY_VERIFY_WITH_TIMEOUT(Marked(C1), TIMEOUT_MS);
    }

    void ANewAdapterOfAnotherAgentKeepsTheMarks() {
        BootLoaded({{"result", Sessions({C1})}});
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_VERIFY_WITH_TIMEOUT(Marked(C1), TIMEOUT_MS);
        QVERIFY(Publish("claude", {ALPHA}));
        QTRY_VERIFY_WITH_TIMEOUT(Marked(ALPHA), TIMEOUT_MS);
        // An answer of fixchat from now on is held.
        QVERIFY(WriteChatAnswers(
            FixDir(), {{"loaded", QJsonObject{{"holdUntilFile",
                                               Dir_->filePath("never.go")},
                                              {"result", Sessions({})}}}}));
        QVERIFY(Restarted("claude"));
        // The panel has had the event once the mark of claude is gone.
        QTRY_VERIFY_WITH_TIMEOUT(!Marked(ALPHA), TIMEOUT_MS);
        QVERIFY(Marked(C1));
        QVERIFY(Restarted("fixchat"));
        QTRY_VERIFY_WITH_TIMEOUT(!Marked(C1), TIMEOUT_MS);
    }

    void TheMarksStayUntilTheAnswerWhenThePluginsChange() {
        BootLoaded({{"result", Sessions({C1})}});
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_VERIFY_WITH_TIMEOUT(Marked(C1), TIMEOUT_MS);
        const QString gate = Dir_->filePath("loaded.go");
        QVERIFY(WriteChatAnswers(
            FixDir(), {{"loaded", QJsonObject{{"holdUntilFile", gate},
                                              {"result", Sessions({C2})}}}}));
        const qsizetype asked = ChatCalls(FixDir(), "loaded").size();
        emit Api_->Plugins().Changed();
        QTRY_VERIFY_WITH_TIMEOUT(ChatCalls(FixDir(), "loaded").size() > asked,
                                 TIMEOUT_MS);
        QVERIFY(Marked(C1));
        QFile release(gate);
        QVERIFY(release.open(QIODevice::WriteOnly));
        release.close();
        QTRY_VERIFY_WITH_TIMEOUT(Marked(C2), TIMEOUT_MS);
        QVERIFY(!Marked(C1));
    }

    void AnAgentWithNoCommandOrAFailedOneHasNoMarkAndNoError_data() {
        QTest::addColumn<bool>("command");
        QTest::newRow("no command") << false;
        QTest::newRow("failed") << true;
    }

    void AnAgentWithNoCommandOrAFailedOneHasNoMarkAndNoError() {
        QFETCH(bool, command);
        FailOnWarnings();
        BootLoaded(
            {{"error", QJsonObject{{"code", -32603}, {"message", "no"}}}},
            command);
        if (QTest::currentTestFailed()) {
            return;
        }
        if (command) {
            QTRY_VERIFY_WITH_TIMEOUT(!ChatCalls(FixDir(), "loaded").isEmpty(),
                                     TIMEOUT_MS);
        }
        // The panel is past its asks once it shows the event of another agent.
        QVERIFY(Publish("claude", {ALPHA}));
        QTRY_VERIFY_WITH_TIMEOUT(Marked(ALPHA), TIMEOUT_MS);
        Barrier();
        QVERIFY(!Marked(C1) && !Marked(C2));
        QCOMPARE(PanelOf(LIST)->property("notice").toString(), QString());
    }
};

QTEST_MAIN(SessionsSignsTest)
#include "sessions_signs_test.moc"
