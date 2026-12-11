// settings.shellScrollbackLines: the value, the default and what is refused.

#include "core/shell_scrollback.hpp"

#include <QJsonObject>
#include <QJsonValue>
#include <QTest>

using namespace roost;

class ShellScrollbackTest : public QObject {
    Q_OBJECT

private slots:
    void NoKeyGivesTheDefault() {
        const ShellScrollback scrollback = ReadShellScrollback({});
        QCOMPARE(scrollback.Lines, DEFAULT_SHELL_SCROLLBACK_LINES);
        QVERIFY(scrollback.Problem.isEmpty());
    }

    void AWholeNumberInRangeIsTaken_data() {
        QTest::addColumn<int>("lines");
        QTest::newRow("none") << 0;
        QTest::newRow("some") << 12345;
        QTest::newRow("most") << static_cast<int>(MAX_SHELL_SCROLLBACK_LINES);
    }
    void AWholeNumberInRangeIsTaken() {
        QFETCH(int, lines);
        const ShellScrollback scrollback =
            ReadShellScrollback({{"shellScrollbackLines", lines}});
        QCOMPARE(scrollback.Lines, static_cast<std::size_t>(lines));
        QVERIFY(scrollback.Problem.isEmpty());
    }

    void AnythingElseGivesTheDefaultAndAProblem_data() {
        QTest::addColumn<QJsonValue>("value");
        QTest::newRow("negative") << QJsonValue(-1);
        QTest::newRow("over")
            << QJsonValue(static_cast<int>(MAX_SHELL_SCROLLBACK_LINES) + 1);
        QTest::newRow("fraction") << QJsonValue(10.5);
        QTest::newRow("string") << QJsonValue("100");
        QTest::newRow("bool") << QJsonValue(true);
        QTest::newRow("null") << QJsonValue(QJsonValue::Null);
    }
    void AnythingElseGivesTheDefaultAndAProblem() {
        QFETCH(QJsonValue, value);
        const ShellScrollback scrollback =
            ReadShellScrollback({{"shellScrollbackLines", value}});
        QCOMPARE(scrollback.Lines, DEFAULT_SHELL_SCROLLBACK_LINES);
        QVERIFY(scrollback.Problem.contains("shellScrollbackLines"));
    }
};

QTEST_GUILESS_MAIN(ShellScrollbackTest)
#include "shell_scrollback_test.moc"
