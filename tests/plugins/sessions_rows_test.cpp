// The rows of the sessions list: grouping, pins, folding, order, tabs, search.
// The cases are ported from the predecessor's list view, pin and tree tests.

#include <QStringList>
#include <QTest>

#include <vector>

#include "sessions/model/session_rows.hpp"

using namespace roost::sessions;

namespace {

SessionEntry Make(const QString& id, const QString& category = {},
                  const QString& state = QStringLiteral("idle")) {
    SessionEntry entry;
    entry.Agent = QStringLiteral("claude");
    entry.Id = id;
    entry.AgentTitle = id;
    entry.State = state;
    entry.Category = category;
    return entry;
}

// Unread and ranked, as a session that has just become unread.
SessionEntry Unread(SessionEntry entry) {
    entry.Unread = true;
    entry.Ranked = true;
    return entry;
}

QStringList Headers(const RowsResult& result) {
    QStringList out;
    for (const Row& row : result.Rows) {
        if (row.Kind == ERowKind::Header) {
            out << row.Category;
        }
    }
    return out;
}

// The categories of the headers that start the unpinned part.
QStringList StartsUnpinned(const RowsResult& result) {
    QStringList out;
    for (const Row& row : result.Rows) {
        if (row.Kind == ERowKind::Header && row.StartsUnpinned) {
            out << row.Category;
        }
    }
    return out;
}

QStringList Ids(const RowsResult& result) {
    QStringList out;
    for (const Row& row : result.Rows) {
        if (row.Kind == ERowKind::Session) {
            out << row.Id;
        }
    }
    return out;
}

}  // namespace

class SessionsRowsTest : public QObject {
    Q_OBJECT

private slots:
    void PinnedGoFirstInPinOrderAboveUnread();
    void APinnedCategoryWithoutSessionsHasNoHeader();
    void AFoldedCategoryIsAHeaderThatCountsItsSessions();
    void UncategorizedIsLastAmongEquals();
    void UnreadComeFirstInACategoryTheRestKeepRoostdsOrder();
    void TheArchiveViewShowsOnlyTheArchived();
    void TheActiveTabHidesTheDoneButNotTheOpened();
    void TheUnreadTabKeepsTheUnreadAndTheOpened();
    void SearchNeedsEveryWordAnywhereIgnoringCase();
    void SearchFindsTheGivenNameTheStateAndUncategorized();
    void TheOrderFollowsRankedNotUnread();
    void ARepeatedPinTakesItsLastPlace();
    void SearchSplitsOnUnicodeWhitespace();
    void CountsIgnoreTheTabAndTheQuery();
    void AnOpenedArchivedSessionIsHiddenOutsideTheArchive();
    void OnlyTheFirstUnpinnedHeaderAfterAPinnedOneStartsUnpinned();
    void TheWaitingTextFloorsTheMinutesThenTheHours();
    void ShortPathCutsEveryFolderButTheLastToItsFirstCharacter();
    void TheWaitingRowCarriesTheStamp();
    void WaitingLongestPutsTheOldestWaitFirstThenRankedThenTheRest();
    void RecentActivityPutsTheLatestFirstAndFallsBackToStartedAt();
    void AFlatOrderHasNoHeadersAndIgnoresPinsAndFolds();
    void AFlatOrderKeepsTheTabsTheSearchAndTheArchiveAsFilters();
    void TheOldestWaitingIsTheSmallestStampOfTheNotArchived();
    void TheOldestWaitingGoesRoundTheQueueFromTheOpenSession();
    void AnEndedSessionWaitsBehindTheLiveOnes();
};

void SessionsRowsTest::PinnedGoFirstInPinOrderAboveUnread() {
    const std::vector<SessionEntry> sessions = {Unread(Make("a", "alpha")),
                                                Make("b", "beta"),
                                                Make("c", "gamma"), Make("d")};
    ViewState view;
    view.Pinned = {QStringLiteral("gamma"), QString()};
    QCOMPARE(Headers(BuildRows(sessions, view)),
             (QStringList{QStringLiteral("gamma"), QString(),
                          QStringLiteral("alpha"), QStringLiteral("beta")}));
    QVERIFY(BuildRows(sessions, view).Rows.front().Pinned);
}

void SessionsRowsTest::APinnedCategoryWithoutSessionsHasNoHeader() {
    ViewState view;
    view.Pinned = {QStringLiteral("gone")};
    QCOMPARE(Headers(BuildRows({Make("a", "alpha")}, view)),
             QStringList{QStringLiteral("alpha")});
}

void SessionsRowsTest::AFoldedCategoryIsAHeaderThatCountsItsSessions() {
    const std::vector<SessionEntry> sessions = {
        Make("a", "alpha"), Unread(Make("b", "alpha")), Make("c", "beta")};
    ViewState view;
    view.Folded = {QStringLiteral("alpha")};
    const RowsResult result = BuildRows(sessions, view);
    QCOMPARE(result.Rows.size(), size_t{3});  // header alpha, header beta, c
    QCOMPARE(result.Rows[0].Category, QStringLiteral("alpha"));
    QVERIFY(result.Rows[0].Folded);
    QCOMPARE(result.Rows[0].Count, 2);
    QCOMPARE(result.Rows[0].UnreadCount, 1);
    QCOMPARE(Ids(result), QStringList{QStringLiteral("c")});
}

void SessionsRowsTest::UncategorizedIsLastAmongEquals() {
    // "" would sort first by name: only its own key puts it last.
    const std::vector<SessionEntry> sessions = {Make("a"), Make("b", "beta"),
                                                Make("c", "zeta")};
    QCOMPARE(Headers(BuildRows(sessions, {})),
             (QStringList{QStringLiteral("beta"), QStringLiteral("zeta"),
                          QString()}));
    // More unread beats being last.
    const std::vector<SessionEntry> fresh = {Unread(Make("a")),
                                             Make("b", "beta")};
    QCOMPARE(Headers(BuildRows(fresh, {})),
             (QStringList{QString(), QStringLiteral("beta")}));
}

void SessionsRowsTest::UnreadComeFirstInACategoryTheRestKeepRoostdsOrder() {
    // Neither the unread nor the rest are in alphabetical order.
    const std::vector<SessionEntry> sessions = {
        Make("e", "x"), Make("c", "x"), Unread(Make("d", "x")), Make("b", "x"),
        Unread(Make("a", "x"))};
    QCOMPARE(Ids(BuildRows(sessions, {})),
             (QStringList{QStringLiteral("d"), QStringLiteral("a"),
                          QStringLiteral("e"), QStringLiteral("c"),
                          QStringLiteral("b")}));
}

void SessionsRowsTest::TheArchiveViewShowsOnlyTheArchived() {
    SessionEntry archived = Make("old");
    archived.Archived = true;
    const std::vector<SessionEntry> sessions = {Make("new"), archived};
    ViewState view;
    QCOMPARE(Ids(BuildRows(sessions, view)),
             QStringList{QStringLiteral("new")});
    view.ViewArchive = true;
    const RowsResult result = BuildRows(sessions, view);
    QCOMPARE(Ids(result), QStringList{QStringLiteral("old")});
    QVERIFY(result.Rows.back().Archived);
    QCOMPARE(result.Counts.All, 1);
}

void SessionsRowsTest::TheActiveTabHidesTheDoneButNotTheOpened() {
    const std::vector<SessionEntry> sessions = {Make("run", {}, "working"),
                                                Make("fin", {}, "done"),
                                                Make("shown", {}, "done")};
    ViewState view;
    view.Tab = ETab::Active;
    QCOMPARE(Ids(BuildRows(sessions, view)),
             QStringList{QStringLiteral("run")});
    view.Opened = QStringLiteral("claude/shown");
    const RowsResult result = BuildRows(sessions, view);
    QCOMPARE(Ids(result),
             (QStringList{QStringLiteral("run"), QStringLiteral("shown")}));
    QVERIFY(result.Rows.back().IsOpen);
    // The counts are those of the archive view, not of the tab.
    QCOMPARE(result.Counts, (TabCounts{3, 1, 0}));
}

void SessionsRowsTest::TheUnreadTabKeepsTheUnreadAndTheOpened() {
    const std::vector<SessionEntry> sessions = {Unread(Make("new", {}, "done")),
                                                Make("read", {}, "done"),
                                                Make("shown", {}, "done")};
    ViewState view;
    view.Tab = ETab::Unread;
    QCOMPARE(Ids(BuildRows(sessions, view)),
             QStringList{QStringLiteral("new")});
    view.Opened = QStringLiteral("claude/shown");
    QCOMPARE(Ids(BuildRows(sessions, view)),
             (QStringList{QStringLiteral("new"), QStringLiteral("shown")}));
}

void SessionsRowsTest::SearchNeedsEveryWordAnywhereIgnoringCase() {
    SessionEntry one = Make("one", "Work", "working");
    one.Name = QStringLiteral("Fix the Parser");
    SessionEntry two = Make("two", "Work", "idle");
    two.Name = QStringLiteral("Fix the lexer");
    const std::vector<SessionEntry> sessions = {one, two};
    ViewState view;
    view.Query = QStringLiteral("  PARSER fix ");
    QCOMPARE(Ids(BuildRows(sessions, view)),
             QStringList{QStringLiteral("one")});
    view.Query =
        QStringLiteral("fix work");  // a word of the name, one of the category
    QCOMPARE(Ids(BuildRows(sessions, view)),
             (QStringList{QStringLiteral("one"), QStringLiteral("two")}));
    view.Query = QStringLiteral(
        "parser lexer");  // each found in a different session only
    QVERIFY(Ids(BuildRows(sessions, view)).isEmpty());
    // Counts are taken before the query.
    QCOMPARE(BuildRows(sessions, view).Counts.All, 2);
}

void SessionsRowsTest::SearchFindsTheGivenNameTheStateAndUncategorized() {
    SessionEntry named = Make("bg-1", {}, "blocked");
    named.AgentTitle = QStringLiteral("adapter title");
    named.Name = QStringLiteral("my name");
    const std::vector<SessionEntry> sessions = {named, Make("other", "work")};
    ViewState view;
    view.Query = QStringLiteral("my");
    QCOMPARE(Ids(BuildRows(sessions, view)),
             QStringList{QStringLiteral("bg-1")});
    view.Query = QStringLiteral(
        "adapter");  // the adapter's title is hidden by the given name
    QVERIFY(Ids(BuildRows(sessions, view)).isEmpty());
    view.Query = QStringLiteral("blocked");
    QCOMPARE(Ids(BuildRows(sessions, view)),
             QStringList{QStringLiteral("bg-1")});
    view.Query = QStringLiteral("uncategorized");
    QCOMPARE(Ids(BuildRows(sessions, view)),
             QStringList{QStringLiteral("bg-1")});
    // The word the row shows finds the session as the raw state does: a
    // blocked and a needs_input session are "waiting", and a working one is
    // not.
    view.Query = QStringLiteral("waiting");
    QCOMPARE(Ids(BuildRows(sessions, view)),
             QStringList{QStringLiteral("bg-1")});
    const std::vector<SessionEntry> states = {Make("b", "x", "blocked"),
                                              Make("n", "x", "needs_input"),
                                              Make("w", "x", "working")};
    view.Query = QStringLiteral("waiting");
    QCOMPARE(Ids(BuildRows(states, view)),
             (QStringList{QStringLiteral("b"), QStringLiteral("n")}));
    view.Query = QStringLiteral("needs_input");
    QCOMPARE(Ids(BuildRows(states, view)), QStringList{QStringLiteral("n")});
    view.Query = QStringLiteral("x waiting");
    QCOMPARE(Ids(BuildRows(states, view)),
             (QStringList{QStringLiteral("b"), QStringLiteral("n")}));
    // Without a given name the adapter's title is searched.
    named.Name.clear();
    view.Query = QStringLiteral("adapter");
    QCOMPARE(Ids(BuildRows({named}, view)),
             QStringList{QStringLiteral("bg-1")});
    QCOMPARE(BuildRows({named}, view).Rows.back().Title,
             QStringLiteral("adapter title"));
}

void SessionsRowsTest::TheOrderFollowsRankedNotUnread() {
    SessionEntry justRead = Make("read", "x");
    justRead.Ranked = true;  // was unread when the order was taken
    SessionEntry fresh = Make("fresh", "x");
    fresh.Unread = true;  // not ranked yet
    const std::vector<SessionEntry> sessions = {Make("a", "x"), fresh,
                                                justRead};
    QCOMPARE(Ids(BuildRows(sessions, {})),
             (QStringList{QStringLiteral("read"), QStringLiteral("a"),
                          QStringLiteral("fresh")}));
    // The Unread tab and the counts take the live flag.
    ViewState view;
    view.Tab = ETab::Unread;
    const RowsResult result = BuildRows(sessions, view);
    QCOMPARE(Ids(result), QStringList{QStringLiteral("fresh")});
    QCOMPARE(result.Counts.Unread, 1);
    // Ranked moves a group up, too.
    SessionEntry other = Make("o", "y");
    other.Ranked = true;
    QCOMPARE(Headers(BuildRows({Make("a", "x"), other}, {})),
             (QStringList{QStringLiteral("y"), QStringLiteral("x")}));
}

void SessionsRowsTest::ARepeatedPinTakesItsLastPlace() {
    // As the predecessor's {cat: i for i, cat in enumerate(pins)}.
    const std::vector<SessionEntry> sessions = {Make("a", "x"), Make("b", "y")};
    ViewState view;
    view.Pinned = {QStringLiteral("x"), QStringLiteral("y"),
                   QStringLiteral("x")};
    QCOMPARE(Headers(BuildRows(sessions, view)),
             (QStringList{QStringLiteral("y"), QStringLiteral("x")}));
}

void SessionsRowsTest::SearchSplitsOnUnicodeWhitespace() {
    SessionEntry one = Make("one");
    one.Name = QStringLiteral("fix parser");
    const std::vector<SessionEntry> sessions = {one, Make("two")};
    ViewState view;
    for (const QChar space : {QChar(0x00A0), QChar(0x3000)}) {
        view.Query = QStringLiteral("fix") + space + QStringLiteral("parser");
        QCOMPARE(Ids(BuildRows(sessions, view)),
                 QStringList{QStringLiteral("one")});
    }
}

void SessionsRowsTest::CountsIgnoreTheTabAndTheQuery() {
    const std::vector<SessionEntry> sessions = {
        Unread(Make("run", {}, "working")), Unread(Make("fin", {}, "done")),
        Make("idle"), Make("old", {}, "done")};
    const TabCounts all{4, 2, 2};
    QCOMPARE(BuildRows(sessions, {}).Counts, all);
    ViewState view;
    view.Tab = ETab::Unread;
    QCOMPARE(BuildRows(sessions, view).Counts, all);
    view.Query = QStringLiteral("run");
    QCOMPARE(Ids(BuildRows(sessions, view)),
             QStringList{QStringLiteral("run")});
    QCOMPARE(BuildRows(sessions, view).Counts, all);
    view.Tab = ETab::Active;
    QCOMPARE(BuildRows(sessions, view).Counts, all);
}

void SessionsRowsTest::AnOpenedArchivedSessionIsHiddenOutsideTheArchive() {
    SessionEntry archived = Make("old");
    archived.Archived = true;
    ViewState view;
    view.Opened = QStringLiteral("claude/old");
    QVERIFY(BuildRows({archived, Make("new")}, view).Rows.size() == 2);
    QCOMPARE(Ids(BuildRows({archived, Make("new")}, view)),
             QStringList{QStringLiteral("new")});
    view.Tab = ETab::Active;
    QCOMPARE(Ids(BuildRows({archived, Make("new")}, view)),
             QStringList{QStringLiteral("new")});
}

void SessionsRowsTest::
    OnlyTheFirstUnpinnedHeaderAfterAPinnedOneStartsUnpinned() {
    const std::vector<SessionEntry> sessions = {
        Make("a", "alpha"), Make("b", "beta"), Make("c", "gamma")};
    auto pinned = [](QStringList categories) {
        ViewState view;
        view.Pinned = std::move(categories);
        return view;
    };

    // None pinned: no line.
    QVERIFY(StartsUnpinned(BuildRows(sessions, {})).isEmpty());
    // All pinned: nothing below the pinned ones.
    QVERIFY(
        StartsUnpinned(BuildRows(sessions, pinned({"alpha", "beta", "gamma"})))
            .isEmpty());
    // Mixed: the first unpinned header, and only it.
    QCOMPARE(StartsUnpinned(BuildRows(sessions, pinned({"gamma"}))),
             QStringList{QStringLiteral("alpha")});
    QCOMPARE(StartsUnpinned(BuildRows(sessions, pinned({"beta", "gamma"}))),
             QStringList{QStringLiteral("alpha")});
    // A folded last pinned category is still the last pinned row.
    ViewState folded = pinned({"gamma"});
    folded.Folded = {QStringLiteral("gamma")};
    QCOMPARE(StartsUnpinned(BuildRows(sessions, folded)),
             QStringList{QStringLiteral("alpha")});
    // A tab that hides the pinned side: no line.
    const std::vector<SessionEntry> byState = {Make("a", "alpha", "working"),
                                               Make("g", "gamma", "done")};
    ViewState tab;
    tab.Pinned = {QStringLiteral("gamma")};
    tab.Tab = ETab::Active;
    QCOMPARE(Headers(BuildRows(byState, tab)),
             QStringList{QStringLiteral("alpha")});
    QVERIFY(StartsUnpinned(BuildRows(byState, tab)).isEmpty());
    // A tab that hides the unpinned side: no line.
    tab.Pinned = {QStringLiteral("alpha")};
    QCOMPARE(Headers(BuildRows(byState, tab)),
             QStringList{QStringLiteral("alpha")});
    QVERIFY(StartsUnpinned(BuildRows(byState, tab)).isEmpty());
    // A query that hides the pinned side, or the other one.
    ViewState query = pinned({"gamma"});
    query.Query = QStringLiteral("alpha");
    QVERIFY(StartsUnpinned(BuildRows(sessions, query)).isEmpty());
    query.Query = QStringLiteral("gamma");
    QVERIFY(StartsUnpinned(BuildRows(sessions, query)).isEmpty());
    // A pinned category with no session has no header and does not move the
    // line: it is still above the first unpinned header, below the real one.
    QCOMPARE(StartsUnpinned(BuildRows(sessions, pinned({"gone", "gamma"}))),
             QStringList{QStringLiteral("alpha")});
    QVERIFY(StartsUnpinned(BuildRows(sessions, pinned({"gone"}))).isEmpty());
}

void SessionsRowsTest::TheWaitingTextFloorsTheMinutesThenTheHours() {
    constexpr qint64 since = 1'700'000'000'000;
    const auto text = [&](qint64 afterMs) {
        return WaitingText(since, since + afterMs);
    };
    QCOMPARE(text(0), QStringLiteral("waiting < 1 min"));
    QCOMPARE(text(59'000), QStringLiteral("waiting < 1 min"));
    QCOMPARE(text(60'000), QStringLiteral("waiting 1 min"));
    QCOMPARE(text(12 * 60'000 + 5'000), QStringLiteral("waiting 12 min"));
    QCOMPARE(text(3'599'000), QStringLiteral("waiting 59 min"));
    QCOMPARE(text(3'600'000), QStringLiteral("waiting 1 h"));
    QCOMPARE(text(125 * 60'000), QStringLiteral("waiting 2 h"));
    QCOMPARE(text(30 * 3'600'000LL), QStringLiteral("waiting 30 h"));
    // A stamp after the clock (skew) is under a minute, not negative.
    QCOMPARE(text(-5'000), QStringLiteral("waiting < 1 min"));
    // No stamp: the bare word, as before.
    QCOMPARE(WaitingText(0, since), QStringLiteral("waiting"));
}

void SessionsRowsTest::ShortPathCutsEveryFolderButTheLastToItsFirstCharacter() {
    const QString home = QStringLiteral("/Users/alice");
    const auto shorten = [&](const char* path) {
        return ShortPath(QString::fromUtf8(path), home);
    };
    QCOMPARE(shorten("/Users/alice"), QStringLiteral("~"));
    QCOMPARE(shorten("/Users/alice/roost"), QStringLiteral("~/roost"));
    QCOMPARE(shorten("/Users/alice/my/long/path"),
             QStringLiteral("~/m/l/path"));
    QCOMPARE(shorten("/Users/alice/.config/roost/x"),
             QStringLiteral("~/.c/r/x"));
    QCOMPARE(shorten("/Users/alice/work/.hidden"),
             QStringLiteral("~/w/.hidden"));
    QCOMPARE(shorten("/usr/local/bin"), QStringLiteral("/u/l/bin"));
    QCOMPARE(shorten("/work/a-long-folder/beta"), QStringLiteral("/w/a/beta"));
    QCOMPARE(shorten("/"), QStringLiteral("/"));
    QCOMPARE(shorten(""), QString());
    // Only starts like the home: not under it.
    QCOMPARE(shorten("/Users/alice2/x"), QStringLiteral("/U/a/x"));
    QCOMPARE(shorten("/Users/alice2"), QStringLiteral("/U/alice2"));
    // A trailing slash and a wide first character.
    QCOMPARE(shorten("/usr/local/"), QStringLiteral("/u/local"));
    QCOMPARE(ShortPath(QStringLiteral("/\U0001F600dir/x"), home),
             QStringLiteral("/\U0001F600/x"));
    // No home to compare with: nothing becomes "~".
    QCOMPARE(ShortPath(QStringLiteral("/Users/alice/x"), QString()),
             QStringLiteral("/U/a/x"));
    QCOMPARE(ShortPath(QStringLiteral("/a/b"), QStringLiteral("/")),
             QStringLiteral("/a/b"));
}

void SessionsRowsTest::TheWaitingRowCarriesTheStamp() {
    SessionEntry waiting = Make("w", {}, "blocked");
    waiting.WaitingSince = 1234;
    const RowsResult rows = BuildRows({waiting}, ViewState{});
    QCOMPARE(rows.Rows.back().WaitingSince, qint64(1234));
}

namespace {

ViewState Flat(ESort sort) {
    ViewState view;
    view.Sort = sort;
    return view;
}

SessionEntry Waiting(const QString& id, qint64 since) {
    SessionEntry entry = Make(id, {}, "blocked");
    entry.WaitingSince = since;
    return entry;
}

SessionEntry Active(const QString& id, qint64 startedAt, qint64 activeAt) {
    SessionEntry entry = Make(id);
    entry.StartedAt = startedAt;
    entry.ActiveAt = activeAt;
    return entry;
}

}  // namespace

void SessionsRowsTest::
    WaitingLongestPutsTheOldestWaitFirstThenRankedThenTheRest() {
    // Two waits and a tie (source order), a ranked session and two others.
    const std::vector<SessionEntry> sessions = {
        Make("plain1"), Waiting("late", 300),  Unread(Make("ranked")),
        Make("plain2"), Waiting("early", 100), Waiting("tie", 300)};
    QCOMPARE(
        Ids(BuildRows(sessions, Flat(ESort::Waiting))),
        (QStringList{"early", "late", "tie", "ranked", "plain1", "plain2"}));
}

void SessionsRowsTest::
    RecentActivityPutsTheLatestFirstAndFallsBackToStartedAt() {
    // `started` has no activeAt: its start counts. `tie` equals `b` and comes
    // after it in the source, so after it in the list. `none` has neither.
    const std::vector<SessionEntry> sessions = {
        Active("a", 10, 500), Active("b", 10, 900), Active("started", 700, 0),
        Active("tie", 10, 900), Make("none")};
    QCOMPARE(Ids(BuildRows(sessions, Flat(ESort::Recent))),
             (QStringList{"b", "tie", "started", "a", "none"}));
}

void SessionsRowsTest::AFlatOrderHasNoHeadersAndIgnoresPinsAndFolds() {
    ViewState view = Flat(ESort::Recent);
    view.Pinned = {"x"};
    view.Folded = {"x", "y"};
    const RowsResult result =
        BuildRows({Active("a", 1, 1), Make("b", "x"), Active("c", 1, 5)}, view);
    // The folded category hides nothing, no row is a header, and the rows
    // still carry the category of the session.
    QCOMPARE(Ids(result), (QStringList{"c", "a", "b"}));
    QCOMPARE(result.Rows.size(), size_t{3});
    QVERIFY(Headers(result).isEmpty());
    QCOMPARE(result.Rows.back().Category, QStringLiteral("x"));
    QCOMPARE(result.Counts.All, 3);
}

void SessionsRowsTest::AFlatOrderKeepsTheTabsTheSearchAndTheArchiveAsFilters() {
    SessionEntry done = Active("done", 1, 9);
    done.State = "done";
    SessionEntry archived = Active("old", 1, 8);
    archived.Archived = true;
    const std::vector<SessionEntry> sessions = {Active("one", 1, 3), done,
                                                Active("two", 1, 4), archived};
    for (const ESort sort : {ESort::Waiting, ESort::Recent}) {
        ViewState view = Flat(sort);
        QCOMPARE(Ids(BuildRows(sessions, view)).size(), qsizetype{3});
        view.Tab = ETab::Active;
        QVERIFY(!Ids(BuildRows(sessions, view)).contains("done"));
        // The opened session stays in the Active tab.
        view.Opened = "claude/done";
        QVERIFY(Ids(BuildRows(sessions, view)).contains("done"));
        view = Flat(sort);
        view.Query = "tw";
        QCOMPARE(Ids(BuildRows(sessions, view)), QStringList{"two"});
        view = Flat(sort);
        view.ViewArchive = true;
        QCOMPARE(Ids(BuildRows(sessions, view)), QStringList{"old"});
        // The counts are those of the archive view the list shows, as ever.
        QCOMPARE(BuildRows(sessions, view).Counts.All, 1);
    }
}

void SessionsRowsTest::TheOldestWaitingIsTheSmallestStampOfTheNotArchived() {
    const auto waiting = [](const QString& id, qint64 since,
                            bool archived = false) {
        SessionEntry entry = Make(id, {}, "blocked");
        entry.WaitingSince = since;
        entry.Archived = archived;
        return entry;
    };
    // Nobody waits, or nobody says since when.
    QVERIFY(OldestWaiting({}) == nullptr);
    QVERIFY(OldestWaiting({Make("a"), waiting("b", 0)}) == nullptr);
    // The oldest stamp wins, whatever the order of the source.
    const std::vector<SessionEntry> sessions{
        waiting("a", 300), Make("w"), waiting("b", 100), waiting("c", 200)};
    QCOMPARE(OldestWaiting(sessions)->Id, QStringLiteral("b"));
    // An archived session is skipped, even the oldest; all archived: none.
    const std::vector<SessionEntry> withArchived{waiting("old", 50, true),
                                                 waiting("b", 100)};
    QCOMPARE(OldestWaiting(withArchived)->Id, QStringLiteral("b"));
    QVERIFY(OldestWaiting({waiting("old", 50, true)}) == nullptr);
    // A tie goes to the source order.
    const std::vector<SessionEntry> tie{waiting("first", 100),
                                        waiting("second", 100)};
    QCOMPARE(OldestWaiting(tie)->Id, QStringLiteral("first"));
}

void SessionsRowsTest::TheOldestWaitingGoesRoundTheQueueFromTheOpenSession() {
    const auto waiting = [](const QString& id, qint64 since,
                            bool archived = false) {
        SessionEntry entry = Make(id, {}, "blocked");
        entry.WaitingSince = since;
        entry.Archived = archived;
        return entry;
    };
    const auto keyOf = [](const QString& id) {
        return SessionKey(Make(id).Agent, id);
    };
    // The source order is not the queue: "c" waits longest.
    const std::vector<SessionEntry> sessions{
        waiting("a", 200), Make("w"), waiting("b", 300), waiting("c", 100),
        waiting("gone", 150, true)};
    // Nothing open, or an open session that does not wait: the oldest.
    QCOMPARE(OldestWaiting(sessions)->Id, QStringLiteral("c"));
    QCOMPARE(OldestWaiting(sessions, keyOf("w"))->Id, QStringLiteral("c"));
    QCOMPARE(OldestWaiting(sessions, keyOf("gone"))->Id, QStringLiteral("c"));
    // The open one waits: the next after it in the queue, c, a, b, c again.
    QCOMPARE(OldestWaiting(sessions, keyOf("c"))->Id, QStringLiteral("a"));
    QCOMPARE(OldestWaiting(sessions, keyOf("a"))->Id, QStringLiteral("b"));
    QCOMPARE(OldestWaiting(sessions, keyOf("b"))->Id, QStringLiteral("c"));
    // Alone in the queue: itself, for the caller to say that no other waits.
    const std::vector<SessionEntry> alone{waiting("a", 200), Make("w")};
    QCOMPARE(OldestWaiting(alone, keyOf("a"))->Id, QStringLiteral("a"));
    QVERIFY(OldestWaiting({Make("w")}, keyOf("w")) == nullptr);
}

void SessionsRowsTest::AnEndedSessionWaitsBehindTheLiveOnes() {
    const auto waiting = [](const QString& id, qint64 since, bool ended) {
        SessionEntry entry = Make(id, {}, "blocked");
        entry.WaitingSince = since;
        entry.Ended = ended;
        return entry;
    };
    const std::vector<SessionEntry> sessions{
        waiting("old-ended", 100, true), Make("w"),
        waiting("new-live", 400, false), waiting("ended", 200, true),
        waiting("live", 300, false)};
    QCOMPARE(Ids(BuildRows(sessions, Flat(ESort::Waiting))),
             (QStringList{"live", "new-live", "old-ended", "ended", "w"}));
    // The key goes round all of them, the ended ones last.
    const SessionEntry* next = OldestWaiting(sessions);
    for (const char* id : {"live", "new-live", "old-ended", "ended", "live"}) {
        QVERIFY(next != nullptr);
        QCOMPARE(next->Id, QString::fromLatin1(id));
        next = OldestWaiting(sessions, SessionKey(next->Agent, next->Id));
    }
}

QTEST_GUILESS_MAIN(SessionsRowsTest)
#include "sessions_rows_test.moc"
