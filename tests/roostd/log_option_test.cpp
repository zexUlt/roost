// The pre-scan of roostd's command line for --log (roostd/log_option.hpp): it
// decides, before the parser runs, whether the message pattern is set, so it
// has to agree with the parser on what names --log.

#include <QTest>

#include <string>
#include <vector>

#include "roostd/log_option.hpp"

using namespace roost;

class LogOptionTest : public QObject {
    Q_OBJECT

private slots:
    void NamesLogOption_data() {
        QTest::addColumn<QStringList>("arguments");
        QTest::addColumn<bool>("names");

        QTest::newRow("none") << QStringList{} << false;
        QTest::newRow("--log file")
            << QStringList{"--log", "roostd.log"} << true;
        QTest::newRow("--log=file") << QStringList{"--log=roostd.log"} << true;
        QTest::newRow("--log=file after another option")
            << QStringList{"--dump-not", "--log=roostd.log"} << true;
        QTest::newRow("another option of the same prefix")
            << QStringList{"--logs", "--log-file=x"} << false;
        // A second --log is the parser's to refuse, the pattern is still set.
        QTest::newRow("--log twice")
            << QStringList{"--log", "a", "--log=b"} << true;
        // What follows "--" is positional.
        QTest::newRow("--log after --")
            << QStringList{"--", "--log", "roostd.log"} << false;
        QTest::newRow("--log=file after --")
            << QStringList{"--", "--log=roostd.log"} << false;
        QTest::newRow("--log before --")
            << QStringList{"--log=roostd.log", "--", "x"} << true;
        // --dump returns before the log is opened.
        QTest::newRow("--dump with --log")
            << QStringList{"--dump", "--log", "roostd.log"} << false;
        QTest::newRow("--log file with --dump after")
            << QStringList{"--log", "roostd.log", "--dump"} << false;
        QTest::newRow("--dump with --log=file")
            << QStringList{"--log=roostd.log", "--dump"} << false;
        QTest::newRow("--dump alone") << QStringList{"--dump"} << false;
        // The value of --log is the next argument, whatever it looks like.
        QTest::newRow("--dump as the value of --log")
            << QStringList{"--log", "--dump"} << true;
        QTest::newRow("-- as the value of --log")
            << QStringList{"--log", "--", "--log=x"} << true;
        QTest::newRow("-- as the value of --log, --dump after")
            << QStringList{"--log", "--", "--dump"} << false;
        // The value that is missing is the parser's error.
        QTest::newRow("--log at the end") << QStringList{"--log"} << true;
    }

    void NamesLogOption() {
        QFETCH(const QStringList, arguments);
        QFETCH(const bool, names);
        // argv[0] is the program.
        std::vector<std::string> storage{"roostd"};
        for (const QString& argument : arguments) {
            storage.push_back(argument.toStdString());
        }
        std::vector<const char*> argv;
        for (const std::string& argument : storage) {
            argv.push_back(argument.c_str());
        }
        QCOMPARE(
            roost::NamesLogOption(static_cast<int>(argv.size()), argv.data()),
            names);
    }

    // argv[0] is never an option, even if it looks like one.
    void TheProgramNameIsNotAnArgument() {
        const char* const argv[] = {"--log=x"};
        QVERIFY(!roost::NamesLogOption(1, argv));
    }
};

QTEST_MAIN(LogOptionTest)
#include "log_option_test.moc"
