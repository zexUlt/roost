// The `session` property of TerminalItem, in a QQmlEngine over the real
// roostd with a fixture plugin whose agent attaches to fake_tui: the item
// opens the session it is given, draws it, sends its input and its size, and
// opens it again when the window reconnects. The slow agent answers
// agent.attachCommand late. With the link modifier held, new output looks for
// the link under the pointer again, once a frame.

#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQmlExtensionPlugin>
#include <QQuickItem>
#include <QQuickWindow>
#include <QRegularExpression>
#include <QSignalSpy>
#include <QTest>

#include <atomic>
#include <memory>

#include "api/api.hpp"
#include "helpers/channels_left.hpp"
#include "helpers/roostd_process.hpp"
#include "helpers/window_teardown.hpp"
#include "qml_api/roost_singleton.hpp"
#include "qml_api/terminal_item.hpp"
#include "terminal/renderer.hpp"
#include "terminal/session_pane.hpp"

using namespace roost;
using roost::testing::ChannelsLeft;
using roost::testing::RoostdProcess;

// The static plugin of module Roost.Api, linked into this executable.
Q_IMPORT_QML_PLUGIN(Roost_ApiPlugin)

namespace {

constexpr int TIMEOUT_MS = 10000;
constexpr int COLUMNS = 80;
constexpr int ROWS = 24;
// How long the slow plugin holds back its answer to agent.attachCommand.
constexpr int SLOW_DELAY_MS = 300;
// Each query answered once; a digit after the 1 would be more than once.
const QRegularExpression ANSWERED_ONCE(
    QStringLiteral(R"(answers da1=1 cpr=1(?!\d))"));
const QRegularExpression ANSWERED_TWICE(
    QStringLiteral(R"(answers da1=2 cpr=2(?!\d))"));

// The item is the page's only child; `ref` is what its session shows.
const char* const QML = R"(
import QtQuick
import Roost.Api

Item {
    property var ref: null
    property alias terminal: terminal
    // What QML reads from `session`: null, not undefined.
    property bool sessionIsNull: terminal.session === null

    TerminalItem {
        id: terminal
        objectName: "terminal"
        anchors.fill: parent
        session: parent.ref
    }
}
)";

// As above, with the session given in the file.
const char* const QML_LITERAL = R"(
import QtQuick
import Roost.Api

Item {
    TerminalItem {
        objectName: "terminal"
        anchors.fill: parent
        session: ({agent: "fast-agent", id: "s1"})
    }
}
)";

QVariantMap Ref(const QString& agent, const QString& id) {
    return {{"agent", agent}, {"id", id}};
}

QString SizeLine(int columns, int rows) {
    return QStringLiteral("size %1x%2").arg(columns).arg(rows);
}

// What the terminal shows, as the VT sequences that rebuild it.
QString Screen(const std::shared_ptr<TerminalSession>& session) {
    if (!session) {
        return {};
    }
    const auto lock = session->Lock();
    return QString::fromUtf8(session->Dump(lock).value_or("dump failed"));
}

// The last size line fake_tui drew: a terminal under a few rows keeps the
// older lines in its scrollback, which the dump shows too.
QString LastSizeLine(const std::shared_ptr<TerminalSession>& session) {
    const QRegularExpression sizeLine(QStringLiteral(R"(size \d+x\d+)"));
    QString last;
    auto matches = sizeLine.globalMatch(Screen(session));
    while (matches.hasNext()) {
        last = matches.next().captured();
    }
    return last;
}

}  // namespace

class TerminalItemSessionTest : public QObject {
    Q_OBJECT

private:
    // The plugin of an agent "<id>-agent" with one session, s1, that attaches
    // to fake_tui.
    bool AddAgent(const QString& plugin, int delayMs) {
        if (!Daemon_->AddFixturePlugin(plugin, FIXTURE_BACKEND_PATH)) {
            return false;
        }
        QFile file(Daemon_->PluginsPath() + u'/' + plugin + "/agent.json");
        if (!file.open(QIODevice::ReadWrite)) {
            return false;
        }
        QJsonObject answers = QJsonDocument::fromJson(file.readAll()).object();
        QJsonObject attach{{"result", QJsonObject{{"program", FAKE_TUI_PATH}}}};
        if (delayMs > 0) {
            attach.insert("delayMs", delayMs);
        }
        answers.insert("agent.attachCommand",
                       QJsonObject{{plugin + "-agent/s1", attach}});
        file.resize(0);
        return file.write(QJsonDocument(answers).toJson()) > 0;
    }

    // The engine with the singleton, and the Api in it unless `withApi` is
    // false. Not connected yet.
    bool PrepareEngine(bool withApi = true) {
        Engine_ = std::make_unique<QQmlEngine>();
        auto* const singleton =
            Engine_->singletonInstance<RoostSingleton*>("Roost.Api", "Roost");
        if (singleton == nullptr) {
            return false;
        }
        if (withApi) {
            // Short retry delays: a restart of roostd under load must not push
            // the next attempt past the test's timeout.
            Api_ = std::make_unique<api::Api>(api::ApiOptions{
                .FirstReconnectDelay = std::chrono::milliseconds{20},
                .MaxReconnectDelay = std::chrono::milliseconds{80}});
            singleton->setApi(*Api_);
        }
        return true;
    }

    // The daemon, the Api connected to it, the engine and a shown window of
    // exactly COLUMNS x ROWS cells.
    bool Prepare() {
        if (!Daemon_->IsValid() || !AddAgent("fast", 0) ||
            !AddAgent("slow", SLOW_DELAY_MS) || !Daemon_->Start(ROOSTD_PATH) ||
            !PrepareEngine()) {
            return false;
        }
        QSignalSpy connected(Api_.get(), &api::Api::Connected);
        Api_->Connect(Daemon_->SocketPath());
        // The signal may be said inside Connect: look at the spy before
        // waiting.
        return !connected.isEmpty() || Api_->IsConnected() ||
               connected.wait(TIMEOUT_MS);
    }

    // The page in the window, sized to a grid unless `sized` is false; then
    // the window is not shown either, and ShowWindow does it after ResizeGrid.
    // Qt Quick frames are counted as drawn when the item rebuilt a row in them.
    bool ShowPage(const char* qml, bool sized = true) {
        Window_ = std::make_unique<QQuickWindow>();
        QQmlComponent component(Engine_.get());
        component.setData(qml, QUrl());
        Page_.reset(qobject_cast<QQuickItem*>(component.create()));
        if (!Page_) {
            qWarning("%s", qPrintable(component.errorString()));
            return false;
        }
        Item_ = Page_->findChild<TerminalItem*>("terminal");
        if (Item_ == nullptr) {
            return false;
        }
        Page_->setParentItem(Window_->contentItem());
        // In the render thread, right after the sync that rebuilt the rows,
        // while the GUI thread waits: the item may be read then. The pointer
        // is copied; the window is gone before the item.
        connect(
            Window_.get(), &QQuickWindow::afterSynchronizing, Window_.get(),
            [this, item = Item_] {
                ++Syncs_;
                if (item->rowsRebuilt() > 0) {
                    ++DrawnFrames_;
                }
            },
            Qt::DirectConnection);
        if (!sized) {
            return true;
        }
        ResizeGrid(COLUMNS, ROWS);
        return ShowWindow();
    }

    bool ShowWindow() {
        Window_->show();
        return QTest::qWaitForWindowExposed(Window_.get()) &&
               QTest::qWaitForWindowActive(Window_.get());
    }

    // The window goes first: its render thread reads the item in each frame.
    void DropPage() {
        if (Page_) {
            Page_->setParentItem(nullptr);
        }
        // Without this ~QQuickWindow may wait forever for its render thread.
        roost::testing::QuiesceWindow(Window_.get());
        Window_.reset();
        Item_ = nullptr;
        Page_.reset();
    }

    // The window and the page, to a grid of the given size.
    void ResizeGrid(int columns, int rows) {
        const CellMetrics cell = MeasureCell(Item_->font());
        Window_->resize(columns * cell.Width, rows * cell.Height);
        Page_->setSize(QSizeF(Window_->size()));
        QCOMPARE(Item_->columns(), columns);
        QCOMPARE(Item_->rows(), rows);
    }

    // The session that the item's pane shows, for its screen.
    std::shared_ptr<TerminalSession> SessionOf() const {
        const auto* const pane = Item_->findChild<SessionPane*>();
        return pane != nullptr ? pane->Session() : nullptr;
    }

    // Waits until the item shows the session and the TUI has had its queries
    // answered: fake_tui reacts to a key only if it arrives in a read of its
    // own.
    void SettleOpen() {
        QTRY_COMPARE_WITH_TIMEOUT(Item_->status(), QStringLiteral("open"),
                                  TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Screen(SessionOf()).contains(ANSWERED_ONCE),
                                 TIMEOUT_MS);
    }

    // The TUI shows a URL as its last input, on row 5, and the pointer is
    // over it with the link modifier held.
    void ShowLinkOfInput() {
        Item_->sendText(QStringLiteral("https://example.com/a"));
        QTRY_VERIFY_WITH_TIMEOUT(
            Screen(SessionOf()).contains("input https://example.com/a total="),
            TIMEOUT_MS);
        const CellMetrics cell = MeasureCell(Item_->font());
        // From another cell first: the window drops a hover that does not
        // move.
        for (const int column : {0, 10}) {
            QTest::mouseEvent(QTest::MouseMove, Window_.get(), Qt::NoButton,
                              Qt::ControlModifier,
                              QPoint(column * cell.Width + cell.Width / 2,
                                     4 * cell.Height + cell.Height / 2));
        }
        QCOMPARE(Item_->hoveredLink(), QStringLiteral("https://example.com/a"));
    }

    std::unique_ptr<RoostdProcess> Daemon_;
    std::unique_ptr<api::Api> Api_;
    std::unique_ptr<QQmlEngine> Engine_;
    std::unique_ptr<QQuickWindow> Window_;
    std::unique_ptr<QQuickItem> Page_;
    TerminalItem* Item_ = nullptr;
    std::atomic<int> DrawnFrames_ = 0;
    // Every frame's sync, counted in the render thread.
    std::atomic<int> Syncs_ = 0;

private slots:
    void init() {
        Daemon_ = std::make_unique<RoostdProcess>();
        DrawnFrames_ = 0;
        Syncs_ = 0;
    }

    void cleanup() {
        // The page and the engine go first, as in main(): the Api outlives
        // them.
        DropPage();
        Engine_.reset();
        Api_.reset();
        Daemon_.reset();
    }

    void ASessionGivenInQmlOpensAndIsDrawn() {
        QVERIFY(Prepare());
        QVERIFY(ShowPage(QML_LITERAL));
        QCOMPARE(Item_->sessionRef(), QVariant(Ref("fast-agent", "s1")));

        QTRY_COMPARE_WITH_TIMEOUT(Item_->status(), QStringLiteral("open"),
                                  TIMEOUT_MS);
        QVERIFY(Item_->statusMessage().isEmpty());
        QTRY_VERIFY_WITH_TIMEOUT(Screen(SessionOf()).contains("fake tui"),
                                 TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(DrawnFrames_ > 0, TIMEOUT_MS);
    }

    // The item has no size when it is created from QML; the session opens
    // once it has one, and the TUI never sees another.
    void ASessionGivenBeforeTheItemHasASizeOpensAtTheRealSize() {
        QVERIFY(Prepare());
        QVERIFY(ShowPage(QML_LITERAL, false));
        auto* const pane = Item_->findChild<SessionPane*>();
        QVERIFY(pane != nullptr);
        QObject scope;
        QString firstSize;
        connect(pane, &SessionPane::Updated, &scope, [&] {
            const auto match =
                QRegularExpression(QStringLiteral(R"(size \d+x\d+)"))
                    .match(Screen(pane->Session()));
            if (firstSize.isEmpty() && match.hasMatch()) {
                firstSize = match.captured();
            }
        });
        QCOMPARE(Item_->status(), QStringLiteral("none"));
        QCOMPARE(Item_->sessionRef(), QVariant(Ref("fast-agent", "s1")));
        // Under a cell is no size either.
        Page_->setSize(QSizeF(3, 3));
        QCOMPARE(Item_->status(), QStringLiteral("none"));

        ResizeGrid(COLUMNS, ROWS);
        QVERIFY(ShowWindow());

        QTRY_COMPARE_WITH_TIMEOUT(Item_->status(), QStringLiteral("open"),
                                  TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!firstSize.isEmpty(), TIMEOUT_MS);
        QCOMPARE(firstSize, SizeLine(COLUMNS, ROWS));
    }

    void SessionReadsNullInQmlUntilThereIsARef() {
        QVERIFY(Prepare());
        QVERIFY(ShowPage(QML));
        QVERIFY(Item_->sessionRef().isNull());
        QVERIFY(Page_->property("sessionIsNull").toBool());

        Page_->setProperty("ref", Ref("fast-agent", "s1"));

        QVERIFY(!Page_->property("sessionIsNull").toBool());

        // An invalid value reads back as null as well.
        Page_->setProperty("ref", QStringLiteral("fast-agent/s1"));

        QCOMPARE(Item_->status(), QStringLiteral("failed"));
        QVERIFY(Item_->sessionRef().isNull());
        QVERIFY(Page_->property("sessionIsNull").toBool());
    }

    // New output that takes the place of the link under the pointer, with
    // the link modifier held, drops the link: the pane's Updated looks for
    // it again.
    void NewOutputLooksForTheLinkUnderThePointerAgain() {
        QVERIFY(Prepare());
        QVERIFY(ShowPage(QML));
        Page_->setProperty("ref", Ref("fast-agent", "s1"));
        SettleOpen();
        ShowLinkOfInput();
        if (QTest::currentTestFailed()) {
            return;
        }

        // Longer input takes row 5: no link under the pointer now. No 'e',
        // 'k', 'q' or 'x', which fake_tui could take for commands.
        Item_->sendText(QStringLiteral("bbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"));
        QTRY_COMPARE_WITH_TIMEOUT(Item_->hoveredLink(), QString(), TIMEOUT_MS);
        QCOMPARE(Item_->cursor().shape(), Qt::ArrowCursor);
    }

    // Output comes in many batches a frame; the link is looked for at most
    // once a frame, not once a batch.
    void OutputBatchesLookForTheLinkAtMostOnceAFrame() {
        QVERIFY(Prepare());
        QVERIFY(ShowPage(QML));
        Page_->setProperty("ref", Ref("fast-agent", "s1"));
        SettleOpen();
        ShowLinkOfInput();
        if (QTest::currentTestFailed()) {
            return;
        }
        auto* const pane = Item_->findChild<SessionPane*>();
        QVERIFY(pane != nullptr);
        // A lookup is made in the polish, before the sync of its frame, while
        // the render thread waits: when the GUI thread reads both counters,
        // the frame of every lookup has been counted.
        const int lookups = Item_->linkLookups();
        const int syncs = Syncs_;

        // The batches of one turn of the event loop, as the IO thread's
        // signals come in.
        constexpr int batches = 10;
        for (int batch = 0; batch < batches; ++batch) {
            emit pane->Updated();
        }
        QTRY_VERIFY_WITH_TIMEOUT(Syncs_ > syncs, TIMEOUT_MS);
        const int looked = Item_->linkLookups() - lookups;
        const int frames = Syncs_ - syncs;
        QVERIFY2(looked >= 1 && looked <= frames,
                 qPrintable(QStringLiteral("%1 lookups in %2 frames")
                                .arg(looked)
                                .arg(frames)));
    }

    void TheSameRefAgainDoesNotReopenAnEndedSession() {
        QVERIFY(Prepare());
        QVERIFY(ShowPage(QML));
        Page_->setProperty("ref", Ref("fast-agent", "s1"));
        SettleOpen();
        Item_->forceActiveFocus();
        QVERIFY(QTest::qWaitFor([&] { return Item_->hasActiveFocus(); }));
        QTest::keyClick(Window_.get(), 'x');
        QTRY_COMPARE_WITH_TIMEOUT(Item_->status(), QStringLiteral("ended"),
                                  TIMEOUT_MS);
        const auto session = SessionOf();
        QSignalSpy refChanged(Item_, &TerminalItem::sessionRefChanged);

        Item_->setSessionRef(Ref("fast-agent", "s1"));

        QCOMPARE(Item_->status(), QStringLiteral("ended"));
        QCOMPARE(SessionOf(), session);
        QCOMPARE(refChanged.count(), 0);
        // Only reopen() opens it again.
        QMetaObject::invokeMethod(Item_, "reopen");
        QCOMPARE(Item_->status(), QStringLiteral("opening"));
    }

    // Not through "none" on the way: a binding on the status would show it.
    void AnInvalidRefGoesStraightToFailed() {
        QVERIFY(Prepare());
        QVERIFY(ShowPage(QML));
        Page_->setProperty("ref", Ref("fast-agent", "s1"));
        SettleOpen();
        QObject scope;
        QStringList statuses;
        connect(Item_, &TerminalItem::statusChanged, &scope,
                [&] { statuses.push_back(Item_->status()); });

        Page_->setProperty("ref", QStringLiteral("fast-agent/s1"));

        QCOMPARE(statuses, QStringList{QStringLiteral("failed")});
        QVERIFY(!SessionOf());
    }

    void TheStatusFollowsTheSessionThroughOpeningToNone() {
        QVERIFY(Prepare());
        QVERIFY(ShowPage(QML));
        QCOMPARE(Item_->status(), QStringLiteral("none"));
        QSignalSpy statusChanged(Item_, &TerminalItem::statusChanged);

        Page_->setProperty("ref", Ref("fast-agent", "s1"));

        QCOMPARE(Item_->status(), QStringLiteral("opening"));
        SettleOpen();

        Page_->setProperty("ref", QVariant::fromValue(nullptr));

        QCOMPARE(Item_->status(), QStringLiteral("none"));
        QVERIFY(!SessionOf());
        QVERIFY(statusChanged.count() >= 3);
    }

    void TypedKeysReachTheTui() {
        QVERIFY(Prepare());
        QVERIFY(ShowPage(QML));
        Page_->setProperty("ref", Ref("fast-agent", "s1"));
        SettleOpen();
        Item_->forceActiveFocus();
        QVERIFY(QTest::qWaitFor([&] { return Item_->hasActiveFocus(); }));

        // 'q' makes fake_tui ask its terminal again.
        QTest::keyClick(Window_.get(), 'q');

        QTRY_VERIFY_WITH_TIMEOUT(Screen(SessionOf()).contains(ANSWERED_TWICE),
                                 TIMEOUT_MS);
    }

    // fake_tui writes what follows its Q to the terminal as output. The
    // output is fed in the IO thread; the properties and the signal are the
    // GUI thread's.
    void TitleDirectoryAndBellOfTheProgramReachTheItem() {
        QVERIFY(Prepare());
        QVERIFY(ShowPage(QML));
        Page_->setProperty("ref", Ref("fast-agent", "s1"));
        SettleOpen();
        QCOMPARE(Item_->title(), QString());
        QCOMPARE(Item_->workingDirectory(), QString());
        QSignalSpy bell(Item_, &TerminalItem::bell);

        Item_->sendText(QStringLiteral("Q\x1b]0;zero\x1b\\"));
        QTRY_COMPARE_WITH_TIMEOUT(Item_->title(), QStringLiteral("zero"),
                                  TIMEOUT_MS);
        Item_->sendText(QStringLiteral("Q\x1b]2;two\x1b\\"));
        QTRY_COMPARE_WITH_TIMEOUT(Item_->title(), QStringLiteral("two"),
                                  TIMEOUT_MS);
        Item_->sendText(QStringLiteral("Q\x1b]7;file://host/tmp/a%20b\x1b\\"));
        QTRY_COMPARE_WITH_TIMEOUT(Item_->workingDirectory(),
                                  QStringLiteral("/tmp/a b"), TIMEOUT_MS);
        // A relative path is no working directory.
        Item_->sendText(QStringLiteral("Q\x1b]7;file:rel/dir\x1b\\"));
        QTRY_COMPARE_WITH_TIMEOUT(Item_->workingDirectory(), QString(),
                                  TIMEOUT_MS);
        QCOMPARE(bell.count(), 0);
        Item_->sendText(QStringLiteral("Q\x07"));
        QTRY_COMPARE_WITH_TIMEOUT(bell.count(), 1, TIMEOUT_MS);
        // A title written after the BEL is a barrier: a second bell for the
        // same BEL would have come by the time the title shows.
        Item_->sendText(QStringLiteral("Q\x1b]2;after\x1b\\"));
        QTRY_COMPARE_WITH_TIMEOUT(Item_->title(), QStringLiteral("after"),
                                  TIMEOUT_MS);
        QCOMPARE(bell.count(), 1);
    }

    // What the program did while nobody showed the session is not news: the
    // item shows the title at once and does not ring for the old bells.
    void ABellRungBeforeTheSessionIsShownDoesNotRingAgain() {
        QVERIFY(Prepare());
        QVERIFY(ShowPage(QML));
        Page_->setProperty("ref", Ref("fast-agent", "s1"));
        SettleOpen();
        Item_->sendText(QStringLiteral("Q\x1b]2;warm\x1b\\"));
        QTRY_COMPARE_WITH_TIMEOUT(Item_->title(), QStringLiteral("warm"),
                                  TIMEOUT_MS);
        QSignalSpy rung(Item_, &TerminalItem::bell);
        Item_->sendText(QStringLiteral("Q\x07"));
        QTRY_COMPARE_WITH_TIMEOUT(rung.count(), 1, TIMEOUT_MS);
        Page_->setProperty("ref", QVariant::fromValue(nullptr));
        QCOMPARE(Item_->title(), QString());
        const SessionKey key{"fast-agent", "s1"};
        QVERIFY(!Api_->Terminals().IsShown(key));
        const auto warm = Api_->Terminals().Session(key);
        QVERIFY(warm);
        {
            const auto lock = warm->Lock();
            QCOMPARE(warm->Title(lock), QStringLiteral("warm"));
            QVERIFY(warm->BellCount(lock) > 0);
        }
        QSignalSpy bell(Item_, &TerminalItem::bell);

        Page_->setProperty("ref", Ref("fast-agent", "s1"));

        // The title comes in the same update that would ring.
        QTRY_COMPARE_WITH_TIMEOUT(Item_->title(), QStringLiteral("warm"),
                                  TIMEOUT_MS);
        QCOMPARE(bell.count(), 0);
    }

    void AResizeOfTheItemReachesThePty() {
        QVERIFY(Prepare());
        QVERIFY(ShowPage(QML));
        Page_->setProperty("ref", Ref("fast-agent", "s1"));
        SettleOpen();
        QVERIFY(Screen(SessionOf()).contains(SizeLine(COLUMNS, ROWS)));

        ResizeGrid(100, 30);

        QTRY_VERIFY_WITH_TIMEOUT(
            Screen(SessionOf()).contains(SizeLine(100, 30)), TIMEOUT_MS);
    }

    // A layout that is being rearranged gives the item no size for a moment,
    // or one under a cell; the PTY must not be sized 1x1 for it: the program
    // redraws for that, and the terminals reflow their text through it and
    // back. Back at a real size the PTY gets that size.
    void AnItemSmallerThanACellLeavesThePtyAlone_data() {
        QTest::addColumn<qreal>("width");
        QTest::addColumn<qreal>("height");
        QTest::newRow("nothing") << 0.0 << 0.0;
        QTest::newRow("no width") << 0.0 << 400.0;
        QTest::newRow("no height") << 640.0 << 0.0;
        QTest::newRow("under a cell") << 3.0 << 3.0;
        QTest::newRow("narrower than a cell") << 3.0 << 400.0;
    }

    void AnItemSmallerThanACellLeavesThePtyAlone() {
        QFETCH(qreal, width);
        QFETCH(qreal, height);
        QVERIFY(Prepare());
        QVERIFY(ShowPage(QML));
        Page_->setProperty("ref", Ref("fast-agent", "s1"));
        SettleOpen();
        Item_->forceActiveFocus();
        QVERIFY(QTest::qWaitFor([&] { return Item_->hasActiveFocus(); }));

        Page_->setSize(QSizeF(width, height));
        // Behind the resize on the connection, so that when fake_tui has
        // answered it again, it has drawn its size for any resize before.
        QTest::keyClick(Window_.get(), 'q');

        QTRY_VERIFY_WITH_TIMEOUT(Screen(SessionOf()).contains(ANSWERED_TWICE),
                                 TIMEOUT_MS);
        QCOMPARE(LastSizeLine(SessionOf()), SizeLine(COLUMNS, ROWS));

        ResizeGrid(100, 30);

        QTRY_COMPARE_WITH_TIMEOUT(LastSizeLine(SessionOf()), SizeLine(100, 30),
                                  TIMEOUT_MS);
    }

    void ATuiThatExitsEndsTheStatusAndEnterReopensWithReopen() {
        QVERIFY(Prepare());
        QVERIFY(ShowPage(QML));
        Page_->setProperty("ref", Ref("fast-agent", "s1"));
        SettleOpen();
        Item_->forceActiveFocus();
        QVERIFY(QTest::qWaitFor([&] { return Item_->hasActiveFocus(); }));

        QTest::keyClick(Window_.get(), 'x');

        QTRY_COMPARE_WITH_TIMEOUT(Item_->status(), QStringLiteral("ended"),
                                  TIMEOUT_MS);
        QCOMPARE(Item_->statusMessage(), QStringLiteral("exited with code 0"));

        QMetaObject::invokeMethod(Item_, "reopen");

        QCOMPARE(Item_->status(), QStringLiteral("opening"));
        QTRY_COMPARE_WITH_TIMEOUT(Item_->status(), QStringLiteral("open"),
                                  TIMEOUT_MS);
    }

    void AnUnknownSessionFails() {
        QVERIFY(Prepare());
        QVERIFY(ShowPage(QML));

        Page_->setProperty("ref", Ref("nope", "s1"));

        QTRY_COMPARE_WITH_TIMEOUT(Item_->status(), QStringLiteral("failed"),
                                  TIMEOUT_MS);
        QVERIFY(!Item_->statusMessage().isEmpty());
    }

    void SomethingThatIsNoSessionRefFails() {
        QVERIFY(Prepare());
        QVERIFY(ShowPage(QML));

        for (const QVariant& value :
             {QVariant(QVariantMap{{"agent", "fast-agent"}}),
              QVariant(QVariantMap{{"agent", "fast-agent"}, {"id", ""}}),
              QVariant(QVariantMap{{"agent", 1}, {"id", "s1"}}),
              QVariant(QStringLiteral("fast-agent/s1"))}) {
            Page_->setProperty("ref", QVariant::fromValue(nullptr));
            QCOMPARE(Item_->status(), QStringLiteral("none"));

            Page_->setProperty("ref", value);

            QCOMPARE(Item_->status(), QStringLiteral("failed"));
            QCOMPARE(Item_->statusMessage(),
                     QStringLiteral("not a SessionRef"));
            QVERIFY(Item_->sessionRef().isNull());
        }
    }

    // The daemon goes: the item says so and keeps the screen; it comes back
    // and the item opens the same session again, by itself.
    void ALostConnectionReopensTheSameSessionWhenBack() {
        QVERIFY(Prepare());
        QVERIFY(ShowPage(QML));
        Page_->setProperty("ref", Ref("fast-agent", "s1"));
        SettleOpen();
        const auto session = SessionOf();

        QVERIFY(Daemon_->Stop());

        QTRY_COMPARE_WITH_TIMEOUT(Item_->status(),
                                  QStringLiteral("disconnected"), TIMEOUT_MS);
        QCOMPARE(SessionOf(), session);
        QVERIFY(Screen(session).contains("fake tui"));

        QVERIFY(Daemon_->Start(ROOSTD_PATH));

        QTRY_COMPARE_WITH_TIMEOUT(Item_->status(), QStringLiteral("open"),
                                  TIMEOUT_MS);
        QCOMPARE(Item_->sessionRef(), QVariant(Ref("fast-agent", "s1")));
        QVERIFY(SessionOf() != session);
        QTRY_VERIFY_WITH_TIMEOUT(Screen(SessionOf()).contains("fake tui"),
                                 TIMEOUT_MS);
    }

    void WithoutAnApiTheStatusIsFailedAndNothingCrashes() {
        QVERIFY(PrepareEngine(false));
        QVERIFY(ShowPage(QML));

        Page_->setProperty("ref", Ref("fast-agent", "s1"));

        QCOMPARE(Item_->status(), QStringLiteral("failed"));
        QCOMPARE(Item_->statusMessage(),
                 QStringLiteral("no roostd API in this window"));
        QMetaObject::invokeMethod(Item_, "reopen");
        QCOMPARE(Item_->status(), QStringLiteral("failed"));
        Page_->setProperty("ref", QVariant::fromValue(nullptr));
        QCOMPARE(Item_->status(), QStringLiteral("none"));
    }

    void ACreatedItemWithoutAnEngineFailsToo() {
        TerminalItem item;
        item.setSessionRef(Ref("fast-agent", "s1"));
        QCOMPARE(item.status(), QStringLiteral("failed"));
        QCOMPARE(item.statusMessage(),
                 QStringLiteral("no roostd API in this window"));
    }

    // The answer finds no item: the session completes into the window's warm
    // terminals, and nothing of the item is touched.
    void AnItemDestroyedWhileOpeningLeavesNoCrash() {
        QVERIFY(Prepare());
        QVERIFY(ShowPage(QML));
        Page_->setProperty("ref", Ref("slow-agent", "s1"));
        QCOMPARE(Item_->status(), QStringLiteral("opening"));

        DropPage();

        // The item's open was asked first, so its answer has been dealt with
        // when this one is answered; the window still holds its channel, as a
        // warm entry that no item shows.
        const SessionKey slow{"slow-agent", "s1"};
        QTRY_COMPARE_WITH_TIMEOUT(Api_->Terminals().Status(slow),
                                  EPaneStatus::Open, TIMEOUT_MS);
        QVERIFY(!Api_->Terminals().IsShown(slow));
        QCOMPARE(ChannelsLeft(Api_->Io(), "slow-agent", "s1", TIMEOUT_MS), 1);

        // The window still serves a new item.
        QVERIFY(ShowPage(QML));
        Page_->setProperty("ref", Ref("fast-agent", "s1"));
        QTRY_COMPARE_WITH_TIMEOUT(Item_->status(), QStringLiteral("open"),
                                  TIMEOUT_MS);
    }
};

QTEST_MAIN(TerminalItemSessionTest)
#include "terminal_item_session_test.moc"
