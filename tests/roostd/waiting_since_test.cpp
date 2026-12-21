// WaitingSince: when a session started to wait, from observations with the
// time passed in.

#include <QSet>
#include <QTest>

#include "roostd/waiting_since.hpp"

using namespace roost;

Q_DECLARE_METATYPE(roost::EAgentState)

class WaitingSinceTest : public QObject {
    Q_OBJECT

private slots:
    void TheFirstBlockedStampsNow() {
        WaitingSince waiting;
        QCOMPARE(waiting.Observe("claude/a", EAgentState::Blocked, 1000),
                 qint64{1000});
    }

    void BlockedAgainLaterKeepsTheFirstStamp() {
        WaitingSince waiting;
        waiting.Observe("claude/a", EAgentState::Blocked, 1000);
        QCOMPARE(waiting.Observe("claude/a", EAgentState::Blocked, 5000),
                 qint64{1000});
    }

    void AnyOtherStateDropsTheStamp_data() {
        QTest::addColumn<EAgentState>("state");
        QTest::newRow("working") << EAgentState::Working;
        QTest::newRow("idle") << EAgentState::Idle;
        QTest::newRow("done") << EAgentState::Done;
        QTest::newRow("failed") << EAgentState::Failed;
    }

    void AnyOtherStateDropsTheStamp() {
        QFETCH(EAgentState, state);
        WaitingSince waiting;
        waiting.Observe("claude/a", EAgentState::Blocked, 1000);
        QCOMPARE(waiting.Observe("claude/a", state, 2000), qint64{0});
        // The drop is real: the next blocked starts a wait of its own.
        QCOMPARE(waiting.Observe("claude/a", EAgentState::Blocked, 3000),
                 qint64{3000});
    }

    void BlockedAfterADropStampsAnew() {
        WaitingSince waiting;
        waiting.Observe("claude/a", EAgentState::Blocked, 1000);
        waiting.Observe("claude/a", EAgentState::Working, 2000);
        QCOMPARE(waiting.Observe("claude/a", EAgentState::Blocked, 4000),
                 qint64{4000});
    }

    void ForgetDropsOneKey() {
        WaitingSince waiting;
        waiting.Observe("claude/a", EAgentState::Blocked, 1000);
        waiting.Observe("claude/b", EAgentState::Blocked, 1000);
        waiting.Forget("claude/a");
        QCOMPARE(waiting.Observe("claude/a", EAgentState::Blocked, 2000),
                 qint64{2000});
        QCOMPARE(waiting.Observe("claude/b", EAgentState::Blocked, 2000),
                 qint64{1000});
    }

    void KeepOnlyDropsTheVanishedIdsOfThatAgentAndNoOther() {
        WaitingSince waiting;
        waiting.Observe("claude/a", EAgentState::Blocked, 1000);
        waiting.Observe("claude/b", EAgentState::Blocked, 1000);
        waiting.Observe("codex/b", EAgentState::Blocked, 1000);
        waiting.KeepOnly("claude", QSet<QString>{"a"});
        QCOMPARE(waiting.Observe("claude/a", EAgentState::Blocked, 2000),
                 qint64{1000});
        QCOMPARE(waiting.Observe("claude/b", EAgentState::Blocked, 2000),
                 qint64{2000});
        QCOMPARE(waiting.Observe("codex/b", EAgentState::Blocked, 2000),
                 qint64{1000});
    }
};

QTEST_GUILESS_MAIN(WaitingSinceTest)
#include "waiting_since_test.moc"
