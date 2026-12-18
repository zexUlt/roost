// The head of the terminal panel (plugin `terminal`): the title and the meta
// line of the shown session, in the header of the layout (PanelHeader), and
// the icon button of the lists. Real
// roostd with the real Claude plugin behind a fake `claude`, the real window;
// the buttons are clicked with the mouse through the window. The sessions
// change as the fake `claude` lists them anew (the file next to it, polled by
// the adapter), so that the head sees the changes of the real model.

#include <QAccessible>
#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QQmlExtensionPlugin>
#include <QQuickItem>
#include <QSaveFile>
#include <QSignalSpy>
#include <QTest>

#include <optional>

#include "helpers/layout_check.hpp"
#include "helpers/layout_window.hpp"
#include "helpers/scoped_env.hpp"
#include "helpers/snapshot.hpp"

using namespace roost;
using namespace roost::testing;

Q_IMPORT_QML_PLUGIN(Roost_ApiPlugin)
Q_IMPORT_QML_PLUGIN(Roost_ShellPlugin)

// The waits of the head are void functions with QTRY_* inside: a failure ends
// the function only. These end the case (or the boot) at the first failure,
// so that it does not go on to more FAILs of the same cause.
#define WAIT_FOR_TITLE(terminal, title)   \
    do {                                  \
        WaitForTitle(terminal, title);    \
        if (QTest::currentTestFailed()) { \
            return;                       \
        }                                 \
    } while (false)
#define WAIT_FOR_META(terminal, meta)     \
    do {                                  \
        WaitForMeta(terminal, meta);      \
        if (QTest::currentTestFailed()) { \
            return;                       \
        }                                 \
    } while (false)

class TerminalHeadTest : public LayoutWindow {
    Q_OBJECT

private:
    QQuickItem* HeadItem(const QString& terminal, const char* name) {
        QQuickItem* panel = PanelByInstance(terminal);
        return panel == nullptr ? nullptr : panel->findChild<QQuickItem*>(name);
    }

    // An item of the header of the layout that the slot of `instance` has.
    QQuickItem* HeaderItem(const QString& instance, const char* name) {
        QQuickItem* slot = SlotByInstance(instance);
        return slot == nullptr ? nullptr : slot->findChild<QQuickItem*>(name);
    }

    // The mouse on the field of the window's top strip, which opens the
    // palette.
    void ClickTheField() {
        auto* const field = Root()->findChild<QQuickItem*>("commandCenter");
        QVERIFY(field != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(field->isVisible() && field->width() > 0,
                                 TIMEOUT_MS);
        QTest::mouseClick(
            Window(), Qt::LeftButton, Qt::NoModifier,
            field->mapToScene(QPointF(field->width() / 2, field->height() / 2))
                .toPoint());
    }

    QString TitleOf(const QString& terminal) {
        const QQuickItem* item = HeaderItem(terminal, "panelHeaderTitle");
        return item == nullptr ? QString() : item->property("text").toString();
    }

    QString MetaOf(const QString& terminal) {
        const QQuickItem* item = HeaderItem(terminal, "panelHeaderSubtitle");
        return item == nullptr ? QString() : item->property("text").toString();
    }

    // A click of the mouse in the middle of the button, once it is laid out.
    void Click(const QString& terminal, const char* name) {
        QTRY_VERIFY_WITH_TIMEOUT(HeadItem(terminal, name) != nullptr &&
                                     HeadItem(terminal, name)->isVisible() &&
                                     HeadItem(terminal, name)->width() > 1,
                                 TIMEOUT_MS);
        const QQuickItem* button = HeadItem(terminal, name);
        const QPoint at =
            button
                ->mapToScene(QPointF(button->width() / 2, button->height() / 2))
                .toPoint();
        QTest::mouseClick(Window(), Qt::LeftButton, Qt::NoModifier, at);
    }

    // What a screen reader says of the item.
    static QString AccessibleName(QQuickItem* item) {
        const QAccessibleInterface* const accessible =
            item == nullptr ? nullptr
                            : QAccessible::queryAccessibleInterface(item);
        return accessible == nullptr ? QString()
                                     : accessible->text(QAccessible::Name);
    }

    // An item of the window's own (the strip), not of a panel.
    QQuickItem* Strip(const char* name) {
        return Root()->findChild<QQuickItem*>(name);
    }

    // The button of the list in the panel of `list`.
    QQuickItem* ButtonOf(const QString& list) {
        return HeadItem(list, "listsButton");
    }

    // A click of the mouse on the button of the strip, once it is there.
    void ClickStrip() {
        QTRY_VERIFY_WITH_TIMEOUT(Strip("listsStripButton") != nullptr &&
                                     Strip("listsStripButton")->isVisible() &&
                                     Strip("listsStripButton")->width() > 1,
                                 TIMEOUT_MS);
        const QQuickItem* button = Strip("listsStripButton");
        QTest::mouseClick(
            Window(), Qt::LeftButton, Qt::NoModifier,
            button
                ->mapToScene(QPointF(button->width() / 2, button->height() / 2))
                .toPoint());
    }

    bool Shown(const QString& instance) {
        if (instance.startsWith("listsStrip")) {
            const QQuickItem* strip = Strip(qPrintable(instance));
            return strip != nullptr && strip->isVisible() && strip->width() > 1;
        }
        const QQuickItem* slot = SlotByInstance(instance);
        return slot != nullptr && slot->isVisible() && slot->width() > 1;
    }

    // The head of the terminal is built and shows `title`.
    void WaitForTitle(const QString& terminal, const QString& title) {
        QTRY_VERIFY_WITH_TIMEOUT(
            HeaderItem(terminal, "panelHeaderTitle") != nullptr, TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(TitleOf(terminal), title, TIMEOUT_MS);
    }

    void WaitForMeta(const QString& terminal, const QString& meta) {
        QTRY_VERIFY_WITH_TIMEOUT(
            HeaderItem(terminal, "panelHeaderSubtitle") != nullptr, TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(MetaOf(terminal), meta, TIMEOUT_MS);
    }

    // `claude agents` lists the sessions of the fixture with `changes[id]`
    // laid over the entry of each session, and without those in `gone`; the
    // file is replaced whole.
    bool List(const QMap<QString, QJsonObject>& changes,
              const QStringList& gone = {}) const {
        QJsonArray listed;
        for (const QJsonValue& value :
             QJsonDocument::fromJson(
                 ReadFile(QStringLiteral(FIXTURES_DIR "/claude_agents.json")))
                 .array()) {
            QJsonObject entry = value.toObject();
            const QString id = entry.value("id").toString();
            if (gone.contains(id)) {
                continue;
            }
            const QJsonObject over = changes.value(id);
            for (auto change = over.begin(); change != over.end(); ++change) {
                entry.insert(change.key(), change.value());
            }
            listed.append(entry);
        }
        QSaveFile agents(AgentsPath());
        return agents.open(QIODevice::WriteOnly) &&
               agents.write(
                   QJsonDocument(listed).toJson(QJsonDocument::Compact)) >= 0 &&
               agents.commit();
    }

    // The title of the session in the model of the list, as the list has it.
    QString ListedTitle(const QString& list, const QString& id) {
        QAbstractItemModel* model = ModelOf(list);
        const int row = RowOfId(list, id);
        return model == nullptr || row < 0
                   ? QString()
                   : model
                         ->data(model->index(row, 0),
                                model->roleNames().key("title"))
                         .toString();
    }

    // The panel is `width` wide (not under what it declares as its least):
    // the list of the pair takes the rest.
    void NarrowTo(int width) {
        width =
            qMax(width,
                 SlotByInstance("terminal")->property("minimumWidth").toInt());
        const int now = static_cast<int>(SlotByInstance("terminal")->width());
        const int list = static_cast<int>(SlotByInstance("list")->width());
        Shell_->SetLayout(
            Stacked({Pair("list", "terminal", list + now - width)}));
        QTRY_VERIFY_WITH_TIMEOUT(
            qAbs(SlotByInstance("terminal")->width() - width) < 2, TIMEOUT_MS);
    }

    // The size line of the fake TUI, which it redraws at SIGWINCH: the size
    // of the PTY, which the item says is its grid.
    QString PtySize(const QString& terminal) {
        const TerminalItem* item = TerminalOf(terminal);
        return QStringLiteral("size %1x%2")
            .arg(item->columns())
            .arg(item->rows());
    }

    void WriteSettings(const QJsonObject& settings) {
        const QFuture<rpc::Result> writing =
            Api_->Store().Set(QStringLiteral("settings"), settings);
        QTRY_VERIFY_WITH_TIMEOUT(writing.isFinished(), TIMEOUT_MS);
        QVERIFY(writing.result());
    }

    bool Visible(const QString& terminal, const char* name) {
        const QQuickItem* item = HeadItem(terminal, name);
        return item != nullptr && item->isVisible();
    }

    // Two terminal panels and no list: a click on a button of one hides
    // nothing, and "Lists" has nothing to hide.
    void BootTwoTerminals() {
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        LayoutNode first;
        first.Instance = "terminal";
        first.Panel = TERMINAL;
        LayoutNode second = first;
        second.Instance = "terminal2";
        Layout layout;
        layout.Root.Kind = ELayoutNodeKind::Split;
        layout.Root.Horizontal = false;
        layout.Root.Sizes = {LayoutSize::Rest(), LayoutSize::Rest()};
        layout.Root.Children = {first, second};
        Shell_->SetLayout(layout);
        QTRY_VERIFY_WITH_TIMEOUT(PanelByInstance("terminal") != nullptr &&
                                     PanelByInstance("terminal2") != nullptr &&
                                     PanelByInstance("list") == nullptr,
                                 TIMEOUT_MS);
        WAIT_FOR_TITLE("terminal", "No session");
        WAIT_FOR_TITLE("terminal2", "No session");
        TerminalOf("terminal")->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(TerminalOf("terminal")->hasActiveFocus(),
                                 TIMEOUT_MS);
    }

    // Two pairs, so that "Lists" has two lists to hide.
    void BootTwoPairs() {
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        Shell_->SetLayout(
            Stacked({Pair("list", "terminal"), Pair("list2", "terminal2")}));
        WaitForLayout({{"list", "terminal"}, {"list2", "terminal2"}});
    }

    std::optional<ScopedEnv> Home_;
    std::optional<ScopedEnv> Socket_;
    std::optional<ScopedEnv> Config_;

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

    void TheTitleAndTheMetaFollowTheSelectedSession() {
        BootTwoPairs();
        if (QTest::currentTestFailed()) {
            return;
        }
        // Without a session: the placeholder and no meta.
        WAIT_FOR_TITLE("terminal", "No session");
        WAIT_FOR_META("terminal", QString());
        QVERIFY(SaveSnapshot(Window(), "without-session"));

        OpenIdIn("list", "terminal", ALPHA);
        WAIT_FOR_TITLE("terminal", "Fix the flaky test");
        WAIT_FOR_META("terminal", "working · /work/alpha");
        // The other terminal shows nothing yet.
        WAIT_FOR_TITLE("terminal2", "No session");
        QVERIFY(SaveSnapshot(Window(), "with-session"));

        // A session that waits is called so, as in the list.
        OpenIdIn("list", "terminal", BETA);
        WAIT_FOR_TITLE("terminal", "Review the PR");
        WAIT_FOR_META("terminal", "waiting · /work/beta");
        WAIT_FOR_TITLE("terminal2", "No session");
    }

    // A session renamed in the list (the name is in the document of the list,
    // roostd serves it as the title): the head of a terminal that shows it
    // takes the name without reopening, and the agent's title again when the
    // name is cleared.
    void TheHeadFollowsARenameInTheListAndItsReset() {
        BootTwoPairs();
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenIdIn("list", "terminal", ALPHA);
        WAIT_FOR_TITLE("terminal", "Fix the flaky test");
        const auto rename = [&](const QString& name) {
            return QMetaObject::invokeMethod(
                ModelOf("list"), "rename",
                Q_ARG(QVariant, QVariant(QVariantMap{{"agent", "claude"},
                                                     {"id", ALPHA}})),
                Q_ARG(QString, name));
        };
        QVERIFY(rename("Given name"));
        WAIT_FOR_TITLE("terminal", "Given name");
        // The list shows the name too, once.
        QTRY_COMPARE_WITH_TIMEOUT(ListedTitle("list", ALPHA),
                                  QString("Given name"), TIMEOUT_MS);
        QVERIFY(rename("Second name"));
        WAIT_FOR_TITLE("terminal", "Second name");
        QVERIFY(rename(QString()));
        WAIT_FOR_TITLE("terminal", "Fix the flaky test");
        QTRY_COMPARE_WITH_TIMEOUT(ListedTitle("list", ALPHA),
                                  QString("Fix the flaky test"), TIMEOUT_MS);
    }

    // The head reads the real model: a rename, a change of state, a change
    // of another session, the session leaving the list and the list being
    // loaded again, in two panels that show the same session.
    void TheTitleFollowsTheModel() {
        BootTwoPairs();
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenIdIn("list", "terminal", ALPHA);
        OpenIdIn("list2", "terminal2", ALPHA);
        const QStringList terminals = {"terminal", "terminal2"};
        for (const QString& terminal : terminals) {
            WAIT_FOR_TITLE(terminal, "Fix the flaky test");
            WAIT_FOR_META(terminal, "working · /work/alpha");
        }

        // A rename, a new cwd and a change of state: one row, and the word
        // the list says for the state.
        QJsonObject renamed{
            {"name", "Renamed"}, {"cwd", "/work/moved"}, {"state", "blocked"}};
        QVERIFY(List({{ALPHA, renamed}}));
        for (const QString& terminal : terminals) {
            WAIT_FOR_TITLE(terminal, "Renamed");
            WAIT_FOR_META(terminal, "waiting · /work/moved");
        }

        // A change of state alone.
        QJsonObject working = renamed;
        working.insert("state", "working");
        QVERIFY(List({{ALPHA, working}}));
        for (const QString& terminal : terminals) {
            WAIT_FOR_META(terminal, "working · /work/moved");
        }

        // A change of another session: the list has it, and the panel does
        // not take its `info` anew (the signal of a `var` comes at every
        // assignment, equal or not).
        const QJsonObject another{{"name", "Another"}, {"state", "idle"}};
        QSignalSpy infoChanged(PanelByInstance("terminal"),
                               SIGNAL(infoChanged()));
        QVERIFY(List({{ALPHA, working}, {BETA, another}}));
        QTRY_COMPARE_WITH_TIMEOUT(ListedTitle("list", BETA), QString("Another"),
                                  TIMEOUT_MS);
        QCOMPARE(infoChanged.count(), 0);
        for (const QString& terminal : terminals) {
            QCOMPARE(TitleOf(terminal), QString("Renamed"));
            QCOMPARE(MetaOf(terminal), QString("working · /work/moved"));
        }
        // A change of the shown session is taken once.
        QJsonObject again = working;
        again.insert("name", "Again");
        again.insert("state", "blocked");
        QVERIFY(List({{ALPHA, again}, {BETA, another}}));
        WAIT_FOR_TITLE("terminal", "Again");
        QCOMPARE(infoChanged.count(), 1);

        // The session leaves the list: the list drops its choice and the
        // panels have no session.
        QVERIFY(List({}, {ALPHA}));
        for (const QString& terminal : terminals) {
            WAIT_FOR_TITLE(terminal, "No session");
            WAIT_FOR_META(terminal, QString());
        }
    }

    // The model is replaced (the daemon goes and comes back) while the panel
    // keeps its session: the head has the id and no meta for as long as the
    // session is not listed, and the title when it is again.
    void TheHeadFallsBackToTheIdWhenTheListIsReloaded() {
        BootTwoPairs();
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenIdIn("list", "terminal", ALPHA);
        WAIT_FOR_TITLE("terminal", "Fix the flaky test");
        WAIT_FOR_META("terminal", "working · /work/alpha");

        StopDaemon();
        WAIT_FOR_TITLE("terminal", ALPHA);
        WAIT_FOR_META("terminal", QString());

        QVERIFY(StartDaemon());
        WAIT_FOR_TITLE("terminal", "Fix the flaky test");
        WAIT_FOR_META("terminal", "working · /work/alpha");
    }

    // The button of the list hides every list into the strip; the button of
    // the strip brings them back with their width. The terminal head has none.
    void ListsHideIntoAStripAndShowFromIt() {
        BootTwoPairs();
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenIdIn("list", "terminal", ALPHA);
        QVERIFY(!Root()->property("listsHidden").toBool());
        QVERIFY(Shown("list") && Shown("list2"));
        QVERIFY(!Shown("listsStrip"));
        const qreal width = SlotByInstance("terminal")->width();
        const qreal listWidth = SlotByInstance("list")->width();

        Click("list", "listsButton");
        QTRY_VERIFY_WITH_TIMEOUT(Root()->property("listsHidden").toBool(),
                                 TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!SlotByInstance("list")->isVisible() &&
                                     !SlotByInstance("list2")->isVisible(),
                                 TIMEOUT_MS);
        QVERIFY(Shell_->CurrentLayout().ListsHidden);
        QTRY_VERIFY_WITH_TIMEOUT(
            Shown("listsStrip") && Shown("listsStripButton"), TIMEOUT_MS);
        QCOMPARE(Strip("listsStrip")->width(), 42.0);
        QVERIFY(HeadItem("terminal", "listsButton") == nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(SlotByInstance("terminal")->width() > width,
                                 TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(StoredLayout().value("listsHidden"),
                                  QJsonValue(true), TIMEOUT_MS);
        QVERIFY(SaveSnapshot(Window(), "lists-hidden"));

        // The button of the strip brings them back, and the list is as wide
        // as it was.
        ClickStrip();
        QTRY_VERIFY_WITH_TIMEOUT(!Root()->property("listsHidden").toBool(),
                                 TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Shown("list") && Shown("list2"), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!Shown("listsStrip"), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(SlotByInstance("list")->width(), listWidth,
                                  TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(SlotByInstance("terminal")->width(), width,
                                  TIMEOUT_MS);
        QVERIFY(!Shell_->CurrentLayout().ListsHidden);
    }

    // Tab reaches the button in the list and in the strip, a click does not
    // take the keyboard; both have a name for the reader of the screen.
    void BothButtonsTakeTabAndHaveNames() {
        BootTwoPairs();
        if (QTest::currentTestFailed()) {
            return;
        }
        const QQuickItem* const inList = ButtonOf("list");
        QVERIFY(inList != nullptr);
        QCOMPARE(inList->property("focusPolicy").toInt(),
                 static_cast<int>(Qt::TabFocus));
        QCOMPARE(inList->property("tip").toString(), QString("Hide lists"));
        // The terminal had the keyboard last: the command of the strip button
        // must not hand the keyboard back to it.
        TerminalOf("terminal")->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(TerminalOf("terminal")->hasActiveFocus(),
                                 TIMEOUT_MS);
        Click("list", "listsButton");
        QTRY_VERIFY_WITH_TIMEOUT(Shown("listsStripButton"), TIMEOUT_MS);
        const QQuickItem* const inStrip = Strip("listsStripButton");
        QCOMPARE(inStrip->property("focusPolicy").toInt(),
                 static_cast<int>(Qt::TabFocus));
        QCOMPARE(inStrip->property("tip").toString(), QString("Show lists"));
        // Both have a name for the reader of the screen.
        QVERIFY(!AccessibleName(ButtonOf("list")).isEmpty());
        QVERIFY(!AccessibleName(Strip("listsStripButton")).isEmpty());
        QVERIFY(!AccessibleName(Strip("listsStrip")).isEmpty());

        // Enter on the button of the strip shows the lists, and the keyboard
        // goes to the list. (Tab reaches it by the policy checked above; a Tab
        // in the window would type into the terminal that has the keyboard.)
        Strip("listsStripButton")->forceActiveFocus(Qt::TabFocusReason);
        QTRY_VERIFY_WITH_TIMEOUT(Strip("listsStripButton")->hasActiveFocus(),
                                 TIMEOUT_MS);
        QTest::keyClick(Window(), Qt::Key_Return);
        QTRY_VERIFY_WITH_TIMEOUT(!Root()->property("listsHidden").toBool(),
                                 TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(PanelByInstance("list")->hasActiveFocus(),
                                 TIMEOUT_MS);
        // The barrier: a late move of the keyboard (to the terminal that had
        // it) would come in these frames, and the list must still have it.
        QVERIFY(roost::testing::WaitForLayout(Window(), TIMEOUT_MS));
        QVERIFY(PanelByInstance("list")->hasActiveFocus());
        QVERIFY(!PanelByInstance("terminal")->hasActiveFocus());
    }

    // The undo of the edit hides the lists again and names the hidden list for
    // the keyboard: that request must not wait for the list and hand it the
    // keyboard when a click of the mouse shows the lists much later.
    void AMouseClickOnTheStripAfterUndoLeavesTheKeyboard() {
        BootTwoPairs();
        if (QTest::currentTestFailed()) {
            return;
        }
        Click("list", "listsButton");
        QTRY_VERIFY_WITH_TIMEOUT(Shown("listsStripButton"), TIMEOUT_MS);
        Strip("listsStripButton")->forceActiveFocus(Qt::TabFocusReason);
        QTRY_VERIFY_WITH_TIMEOUT(Strip("listsStripButton")->hasActiveFocus(),
                                 TIMEOUT_MS);
        QTest::keyClick(Window(), Qt::Key_Return);
        QTRY_VERIFY_WITH_TIMEOUT(!Root()->property("listsHidden").toBool(),
                                 TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(PanelByInstance("list")->hasActiveFocus(),
                                 TIMEOUT_MS);
        Api_->Commands().Run("layout.undo");
        QTRY_VERIFY_WITH_TIMEOUT(Root()->property("listsHidden").toBool(),
                                 TIMEOUT_MS);
        QVERIFY(roost::testing::WaitForLayout(Window(), TIMEOUT_MS));
        // The request for the hidden list is not kept: while it is, the view
        // does not return the keyboard to a panel by itself.
        QVERIFY(Root()
                    ->findChild<QObject*>("layoutView")
                    ->property("pendingFocus")
                    .toString()
                    .isEmpty());
        TerminalOf("terminal")->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(TerminalOf("terminal")->hasActiveFocus(),
                                 TIMEOUT_MS);
        ClickStrip();
        QTRY_VERIFY_WITH_TIMEOUT(!Root()->property("listsHidden").toBool(),
                                 TIMEOUT_MS);
        QVERIFY(roost::testing::WaitForLayout(Window(), TIMEOUT_MS));
        QVERIFY(TerminalOf("terminal")->hasActiveFocus());
        QVERIFY(!PanelByInstance("list")->hasActiveFocus());
    }

    // The button of the head runs its command as a person's: through
    // `runByPerson`, so that a failure is in the strip and the next command of
    // a person takes an old one away (the service says `Started`).
    void TheButtonOfTheListRunsItsCommandAsAPersons() {
        BootTwoPairs();
        if (QTest::currentTestFailed()) {
            return;
        }
        QSignalSpy started(&Api_->Commands(), &api::CommandService::Started);
        Click("list", "listsButton");
        QTRY_COMPARE_WITH_TIMEOUT(started.size(), 1, TIMEOUT_MS);
        QCOMPARE(started.at(0).at(0).toString(), QString("layout.toggleLists"));
        QCOMPARE(started.size(), 1);
    }

    // The head has no button for the palette: the field of the window's top
    // strip opens it (command_center_test).
    void TheHeadHasNoCommandsButton() {
        BootTwoPairs();
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(HeaderItem("terminal", "panelHeader") != nullptr);
        QVERIFY(HeadItem("terminal", "terminalHead") == nullptr);
        QVERIFY(HeadItem("terminal", "listsButton") == nullptr);
        QVERIFY(HeadItem("terminal", "commandsButton") == nullptr);
    }

    // The keys still go to the session after a click on "Lists".
    void TheKeysReachTheSessionAfterAClickOnLists() {
        BootTwoPairs();
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenIdIn("list", "terminal", ALPHA);
        TerminalItem* const terminal = TerminalOf("terminal");
        terminal->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(terminal->hasActiveFocus(), TIMEOUT_MS);

        Click("list", "listsButton");
        QTRY_VERIFY_WITH_TIMEOUT(Root()->property("listsHidden").toBool(),
                                 TIMEOUT_MS);
        // The slot of a panel waits to be shown and sized before it takes the
        // keyboard.
        QTRY_VERIFY_WITH_TIMEOUT(terminal->hasActiveFocus(), TIMEOUT_MS);

        // Each key in a read of its own: the next one goes after the screen
        // has shown the one before.
        int typed = 0;
        for (const char key : {'w', 'o', 'r', 'l', 'd'}) {
            QTest::keyClick(Window(), key);
            ++typed;
            const QRegularExpression total(
                QStringLiteral("total=%1(?!\\d)").arg(typed));
            QTRY_VERIFY2_WITH_TIMEOUT(ScreenOf("terminal").contains(total),
                                      qPrintable(ScreenReport("terminal")),
                                      TIMEOUT_MS);
        }
        QVERIFY2(ScreenOf("terminal").contains(TYPED_WORLD),
                 qPrintable(ScreenReport("terminal")));
    }

    // Markup and a line break in a title or a cwd are text on one line, as
    // the list shows them.
    void MarkupAndLineBreaksAreTextOnOneLine() {
        BootTwoPairs();
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenIdIn("list", "terminal", ALPHA);
        QVERIFY(List({{ALPHA,
                       {{"name", "a <b>x</b>\nb"},
                        {"cwd", "/work/<i>c</i>\nd"},
                        {"state", "blocked"}}}}));
        WAIT_FOR_TITLE("terminal", "a <b>x</b> b");
        WAIT_FOR_META("terminal", "waiting · /work/<i>c</i> d");
        for (const char* name : {"panelHeaderTitle", "panelHeaderSubtitle"}) {
            const QQuickItem* text = HeaderItem("terminal", name);
            QCOMPARE(text->property("textFormat").toInt(),
                     static_cast<int>(Qt::PlainText));
            QCOMPARE(text->property("lineCount").toInt(), 1);
        }
        QCOMPARE(HeaderItem("terminal", "panelHeader")->height(), 76.0);
        QVERIFY(SaveSnapshot(Window(), "markup-title"));
    }

    // In a narrow panel the title keeps 80 px or more and is cut with an
    // ellipsis; the meta is cut in the middle.
    void ANarrowPanelKeepsTheTitle() {
        BootTwoPairs();
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(List({{ALPHA,
                       {{"name", "A title that is much too long for the head"},
                        {"cwd", "/work/some/very/deep/path/ending-here"},
                        {"state", "blocked"}}}}));
        OpenIdIn("list", "terminal", ALPHA);
        WAIT_FOR_TITLE("terminal",
                       "A title that is much too long for the head");
        // Wide: the button.

        // The slot is made anew by a new layout, and the header with it: the
        // title is looked for again after each.
        NarrowTo(220);
        QQuickItem* title = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT(
            (title = HeaderItem("terminal", "panelHeaderTitle")) != nullptr &&
                title->isVisible() && title->width() > 0,
            TIMEOUT_MS);
        QVERIFY2(title->width() >= 80,
                 qPrintable(QString::number(title->width())));
        QVERIFY(title->property("truncated").toBool());
        QCOMPARE(HeaderItem("terminal", "panelHeaderSubtitle")
                     ->property("elide")
                     .toInt(),
                 static_cast<int>(Qt::ElideMiddle));
        QVERIFY(SaveSnapshot(Window(), "narrow-220"));

        NarrowTo(180);
        QTRY_VERIFY_WITH_TIMEOUT(
            (title = HeaderItem("terminal", "panelHeaderTitle")) != nullptr &&
                title->width() > 0,
            TIMEOUT_MS);
        QVERIFY2(title->width() >= 80,
                 qPrintable(QString::number(title->width())));
        QVERIFY(SaveSnapshot(Window(), "narrow-180"));

        // Wide again.
        NarrowTo(640);
    }

    // A large font of the interface: the two lines stay inside the head and
    // the terminal starts below it; the head is 76 again with the normal font.
    void ALargeInterfaceFontKeepsTheTextInsideTheHeader() {
        BootTwoPairs();
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenIdIn("list", "terminal", ALPHA);
        WAIT_FOR_META("terminal", "working · /work/alpha");
        const QQuickItem* head = HeaderItem("terminal", "panelHeader");
        const QQuickItem* title = HeaderItem("terminal", "panelHeaderTitle");
        const QQuickItem* subtitle =
            HeaderItem("terminal", "panelHeaderSubtitle");
        const QQuickItem* panel = PanelByInstance("terminal");
        QQuickItem* const slot = SlotByInstance("terminal");
        QVERIFY(head != nullptr && title != nullptr && subtitle != nullptr);
        QCOMPARE(head->height(), 76.0);
        // The two lines are inside the header, and the panel is under it.
        const auto inside = [&] {
            return title->mapToItem(head, QPointF(0, 0)).y() >= 0 &&
                   subtitle->mapToItem(head, QPointF(0, subtitle->height()))
                           .y() <= head->height() &&
                   panel->mapToItem(slot, QPointF(0, 0)).y() == head->height();
        };

        // Twice the usual size (26): the lines are inside the header.
        WriteSettings({{"uiFontSize", 26}});
        QTRY_VERIFY_WITH_TIMEOUT(head->height() > 76 && inside(), TIMEOUT_MS);
        QVERIFY(SaveSnapshot(Window(), "font26"));

        WriteSettings({{"uiFontSize", 36}});
        QTRY_VERIFY_WITH_TIMEOUT(head->height() > 76, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(inside(), TIMEOUT_MS);
        QVERIFY(SaveSnapshot(Window(), "large-font"));

        WriteSettings({});
        QTRY_COMPARE_WITH_TIMEOUT(head->height(), 76.0, TIMEOUT_MS);
    }

    // The terminal lies under the header with no inset on top, the grid follows
    // the height it has, and the PTY follows the grid; the height is never
    // negative.
    void ThePtyFollowsTheHeightOfTheTerminalUnderTheHeader() {
        BootTwoPairs();
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenIdIn("list", "terminal", ALPHA);
        const QQuickItem* panel = PanelByInstance("terminal");
        QQuickItem* const slot = SlotByInstance("terminal");
        const QQuickItem* head = HeaderItem("terminal", "panelHeader");
        TerminalItem* const terminal = TerminalOf("terminal");
        const QQuickItem* title = HeaderItem("terminal", "panelHeaderTitle");
        QVERIFY(title != nullptr);
        const qreal inset =
            Singleton_->theme()->property("cornerInset").toReal();
        // The first cell starts at the left edge of the terminal item.
        const auto lies = [&] {
            return panel->mapToItem(slot, QPointF(0, 0)).y() ==
                       head->height() &&
                   terminal->y() == 0 &&
                   terminal->height() == panel->height() - inset &&
                   terminal->mapToScene(QPointF(0, 0)).x() ==
                       title->mapToScene(QPointF(0, 0)).x() &&
                   terminal->width() == panel->width() - terminal->x() - inset;
        };
        QTRY_VERIFY_WITH_TIMEOUT(lies(), TIMEOUT_MS);
        QVERIFY(SaveSnapshot(Window(), "terminal-text-inset"));
        QTRY_VERIFY2_WITH_TIMEOUT(
            ScreenOf("terminal").contains(PtySize("terminal")),
            qPrintable(ScreenReport("terminal")), TIMEOUT_MS);

        // The window grows: more rows, and the PTY has them.
        const int rows = terminal->rows();
        Window()->resize(Window()->width(), Window()->height() + 300);
        QTRY_VERIFY_WITH_TIMEOUT(terminal->rows() > rows, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(lies(), TIMEOUT_MS);
        QTRY_VERIFY2_WITH_TIMEOUT(
            ScreenOf("terminal").contains(PtySize("terminal")),
            qPrintable(ScreenReport("terminal")), TIMEOUT_MS);

        // The lists go: more columns, and the PTY has them.
        const int columns = terminal->columns();
        Click("list", "listsButton");
        QTRY_VERIFY_WITH_TIMEOUT(terminal->columns() > columns, TIMEOUT_MS);
        QTRY_VERIFY2_WITH_TIMEOUT(
            ScreenOf("terminal").contains(PtySize("terminal")),
            qPrintable(ScreenReport("terminal")), TIMEOUT_MS);
        ClickStrip();
        QTRY_COMPARE_WITH_TIMEOUT(terminal->columns(), columns, TIMEOUT_MS);
        QTRY_VERIFY2_WITH_TIMEOUT(
            ScreenOf("terminal").contains(PtySize("terminal")),
            qPrintable(ScreenReport("terminal")), TIMEOUT_MS);

        // The window as low as it goes (the panel declares the least height
        // it needs, and the window is not lower than the layout needs): the
        // grid is not negative.
        const qreal least = panel->property("minimumHeight").toReal();
        Window()->resize(Window()->width(), 120);
        QTRY_VERIFY_WITH_TIMEOUT(panel->height() <= least + 2, TIMEOUT_MS);
        QVERIFY(terminal->height() >= 0);
    }
};

QTEST_MAIN(TerminalHeadTest)
#include "terminal_head_test.moc"
