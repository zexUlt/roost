// The reader of the log plugin on real files in a temporary directory, in a
// thread of its own as the model runs it: the first page from the end of the
// files, older pages across `.1`, the budget of a narrow filter, and, while
// shown, appends, a rotation, a truncation, the one batch in flight and the
// interval between batches. Nothing here is a mock of the reader: it reads the
// files the test writes.

#include <QRegularExpression>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

#include <unistd.h>

#include <chrono>
#include <memory>
#include <mutex>
#include <vector>

#include "core/log_file.hpp"
#include "plugins/logs_fixture.hpp"

using namespace roost::logs;
using namespace roost::logs::test;

namespace {

constexpr int TIMEOUT_MS = 15000;

// The line `n` of a file of the fixture, as the tests write them.
QStringList Texts(const QString& tag, int first, int count) {
    QStringList texts;
    for (int n = first; n < first + count; ++n) {
        texts.append(TextOf(tag, n));
    }
    return texts;
}

QStringList TextsOf(const LogBatch& batch) {
    QStringList texts;
    for (const LogLine& line : batch.Lines) {
        texts.append(line.Text);
    }
    return texts;
}

void Start(RunningReader& reader, bool shown) {
    QMetaObject::invokeMethod(&*reader, &LogReader::Start, Qt::QueuedConnection,
                              shown);
}

void SetShown(RunningReader& reader, bool shown) {
    QMetaObject::invokeMethod(&*reader, &LogReader::SetShown,
                              Qt::QueuedConnection, shown);
}

void LoadOlder(RunningReader& reader, const LogFilter& filter = {}) {
    QMetaObject::invokeMethod(&*reader, &LogReader::LoadOlder,
                              Qt::QueuedConnection, filter, 20000, LogResume{});
}

}  // namespace

class LogReaderTest : public QObject {
    Q_OBJECT

    // A directory of its own for each case.
    std::unique_ptr<QTemporaryDir> Dir_;

    QString Path(const QString& name = QStringLiteral("roost.log")) const {
        return Dir_->filePath(name);
    }

    LogReaderOptions Options() const {
        LogReaderOptions options;
        options.Directory = Dir_->path();
        return options;
    }

    // The texts of the lines of all batches from `first` on.
    static QStringList LinesFrom(const Collector& collector, qsizetype first) {
        QStringList texts;
        for (qsizetype i = first; i < collector.Batches().size(); ++i) {
            texts += TextsOf(collector.Batches().at(i));
        }
        return texts;
    }

    // Two polls that ended after this call: the first may have started before
    // the files changed, the second did not.
    static void AfterTwoPolls(QSignalSpy& polled) {
        polled.clear();
        QTRY_VERIFY_WITH_TIMEOUT(polled.count() >= 2, TIMEOUT_MS);
    }

private slots:
    void init() {
        // A reader that is deleted in a thread that is not its own.
        QTest::failOnWarning(
            QRegularExpression(QStringLiteral("Timers cannot be stopped")));
        Dir_ = std::make_unique<QTemporaryDir>();
        QVERIFY(Dir_->isValid());
    }

    void NothingIsReadBeforeStart() {
        QVERIFY(WriteFile(Path(), Numbered("a", 0, 100)));
        QVERIFY(WriteFile(Path("roostd.log"), Numbered("d", 0, 100)));
        RunningReader reader(Options());
        Collector collector(&*reader, true);
        reader.Sync();
        QCOMPARE(reader->BytesRead(), quint64(0));
        QVERIFY(collector.Batches().isEmpty());

        Start(reader, false);
        QTRY_COMPARE_WITH_TIMEOUT(collector.Batches().size(), 1, TIMEOUT_MS);
        QVERIFY(reader->BytesRead() > 0);
    }

    void TheFirstPageIsTheNewestFiveHundredLinesFromTheEnd() {
        QVERIFY(WriteFile(Path(), Numbered("a", 0, 1200)));
        const qint64 size = QFileInfo(Path()).size();
        LogReaderOptions options = Options();
        options.ChunkBytes = 4096;
        RunningReader reader(options);
        Collector collector(&*reader, true);
        Start(reader, false);
        QTRY_COMPARE_WITH_TIMEOUT(collector.Batches().size(), 1, TIMEOUT_MS);

        const LogBatch& batch = collector.Batches().at(0);
        QCOMPARE(batch.Kind, LogBatch::Type::Initial);
        QCOMPARE(TextsOf(batch), Texts("a", 700, 500));
        QVERIFY(batch.OlderLeft);
        QVERIFY(!batch.BudgetHit);
        // From the end: not the whole file.
        QVERIFY2(qint64(batch.BytesRead) < size * 3 / 4,
                 qPrintable(QString::number(batch.BytesRead)));
        QCOMPARE(batch.Lines.front().Pid, qint64(4242));
        QCOMPARE(batch.Lines.front().Origin, Source::Roost);
    }

    void ALineLongerThanTheChunkIsWhole() {
        QVERIFY(WriteFile(Path(), Numbered("a", 0, 300)));
        LogReaderOptions options = Options();
        options.ChunkBytes = 37;
        RunningReader reader(options);
        Collector collector(&*reader, true);
        Start(reader, false);
        QTRY_COMPARE_WITH_TIMEOUT(collector.Batches().size(), 1, TIMEOUT_MS);
        QCOMPARE(TextsOf(collector.Batches().at(0)), Texts("a", 0, 300));
    }

    void TheTwoFilesMergeByTime() {
        QByteArray roost;
        QByteArray roostd;
        for (int n = 0; n < 600; ++n) {
            (n % 2 == 0 ? roost : roostd) +=
                LineAt(n, 'I', QStringLiteral("test"), TextOf("x", n));
        }
        QVERIFY(WriteFile(Path(), roost));
        QVERIFY(WriteFile(Path("roostd.log"), roostd));
        RunningReader reader(Options());
        Collector collector(&*reader, true);
        Start(reader, false);
        QTRY_COMPARE_WITH_TIMEOUT(collector.Batches().size(), 1, TIMEOUT_MS);

        const LogBatch& batch = collector.Batches().at(0);
        QCOMPARE(TextsOf(batch), Texts("x", 100, 500));
        for (size_t i = 0; i < batch.Lines.size(); ++i) {
            QCOMPARE(batch.Lines[i].Origin,
                     (100 + i) % 2 == 0 ? Source::Roost : Source::Roostd);
        }
    }

    void RawLinesStayWhereTheyWereWritten() {
        QByteArray roostd = "raw one\n";
        roostd += LineAt(5, 'W', QString(), TextOf("d", 5));
        roostd += "raw two\n";
        QByteArray roost = LineAt(3, 'I', QString(), TextOf("r", 3));
        roost += LineAt(7, 'I', QString(), TextOf("r", 7));
        QVERIFY(WriteFile(Path(), roost));
        QVERIFY(WriteFile(Path("roostd.log"), roostd));
        RunningReader reader(Options());
        Collector collector(&*reader, true);
        Start(reader, false);
        QTRY_COMPARE_WITH_TIMEOUT(collector.Batches().size(), 1, TIMEOUT_MS);

        const LogBatch& batch = collector.Batches().at(0);
        QCOMPARE(TextsOf(batch),
                 (QStringList{TextOf("r", 3), "raw one", TextOf("d", 5),
                              TextOf("r", 7), "raw two"}));
        QCOMPARE(batch.Lines[1].Severity, Level::None);
        QCOMPARE(batch.Lines[1].TimeMs, qint64(-1));
        QCOMPARE(batch.Lines[1].Origin, Source::Roostd);
        QCOMPARE(batch.Lines[2].Severity, Level::Warning);
    }

    void OlderPagesFollowOneAfterAnother() {
        QVERIFY(WriteFile(Path(), Numbered("a", 0, 1200)));
        RunningReader reader(Options());
        Collector collector(&*reader, true);
        Start(reader, false);
        QTRY_COMPARE_WITH_TIMEOUT(collector.Batches().size(), 1, TIMEOUT_MS);
        LoadOlder(reader);
        QTRY_COMPARE_WITH_TIMEOUT(collector.Batches().size(), 2, TIMEOUT_MS);
        LoadOlder(reader);
        QTRY_COMPARE_WITH_TIMEOUT(collector.Batches().size(), 3, TIMEOUT_MS);

        QCOMPARE(collector.Batches().at(1).Kind, LogBatch::Type::Older);
        QCOMPARE(TextsOf(collector.Batches().at(1)), Texts("a", 200, 500));
        QVERIFY(collector.Batches().at(1).OlderLeft);
        QCOMPARE(TextsOf(collector.Batches().at(2)), Texts("a", 0, 200));
        QVERIFY(!collector.Batches().at(2).OlderLeft);
    }

    void AnOlderPageCrossesIntoTheRotatedFileAtOffsetZero() {
        QVERIFY(WriteFile(Path(), Numbered("a", 500, 100)));
        // The last line of the rotated file has no newline: it is whole.
        QByteArray rotated = Numbered("a", 0, 500);
        rotated.chop(1);
        QVERIFY(WriteFile(Path("roost.log.1"), rotated));
        RunningReader reader(Options());
        Collector collector(&*reader, true);
        Start(reader, false);
        QTRY_COMPARE_WITH_TIMEOUT(collector.Batches().size(), 1, TIMEOUT_MS);
        // 100 lines of this file, then 400 of `.1`.
        QCOMPARE(TextsOf(collector.Batches().at(0)), Texts("a", 100, 500));
        QVERIFY(collector.Batches().at(0).OlderLeft);

        LoadOlder(reader);
        QTRY_COMPARE_WITH_TIMEOUT(collector.Batches().size(), 2, TIMEOUT_MS);
        QCOMPARE(TextsOf(collector.Batches().at(1)), Texts("a", 0, 100));
        QVERIFY(!collector.Batches().at(1).OlderLeft);
    }

    void TheSameFileAsItsRotatedNameIsNotReadTwice() {
        QVERIFY(WriteFile(Path(), Numbered("a", 0, 100)));
        QCOMPARE(::link(QFile::encodeName(Path()).constData(),
                        QFile::encodeName(Path("roost.log.1")).constData()),
                 0);
        RunningReader reader(Options());
        Collector collector(&*reader, true);
        Start(reader, false);
        QTRY_COMPARE_WITH_TIMEOUT(collector.Batches().size(), 1, TIMEOUT_MS);
        QCOMPARE(TextsOf(collector.Batches().at(0)), Texts("a", 0, 100));
        QVERIFY(!collector.Batches().at(0).OlderLeft);
    }

    void ANarrowFilterStopsAtTheScanBudgetAndTheNextStepGoesOn() {
        constexpr int lineCount = 3000;
        QVERIFY(WriteFile(Path(), Numbered("a", 0, lineCount)));
        LogReaderOptions options = Options();
        options.ChunkBytes = 1024;
        options.PageLines = 100;
        options.ScanBudgetBytes = 64 * 1024;
        RunningReader reader(options);
        Collector collector(&*reader, true);
        Start(reader, false);
        QTRY_COMPARE_WITH_TIMEOUT(collector.Batches().size(), 1, TIMEOUT_MS);
        QCOMPARE(TextsOf(collector.Batches().at(0)),
                 Texts("a", lineCount - 100, 100));
        QVERIFY(!collector.Batches().at(0).BudgetHit);

        LogFilter filter;
        filter.Text = QStringLiteral("no such text");
        quint64 before = collector.Batches().at(0).BytesRead;
        QStringList older;
        int step = 0;
        bool budgetSeen = false;
        while (collector.Batches().last().OlderLeft) {
            const qsizetype expected = collector.Batches().size() + 1;
            LoadOlder(reader, filter);
            QTRY_COMPARE_WITH_TIMEOUT(collector.Batches().size(), expected,
                                      TIMEOUT_MS);
            const LogBatch& batch = collector.Batches().last();
            // The budget bounds what a step scans, with a block and a line of
            // slack, and what it scanned comes back so that nothing is lost.
            QVERIFY2(
                batch.BytesRead - before <=
                    quint64(options.ScanBudgetBytes + 2 * options.ChunkBytes),
                qPrintable(QString::number(batch.BytesRead - before)));
            before = batch.BytesRead;
            if (batch.OlderLeft) {
                QVERIFY(batch.BudgetHit);
                budgetSeen = true;
            }
            older = TextsOf(batch) + older;
            QVERIFY(++step < 100);
        }
        QVERIFY(budgetSeen);
        QVERIFY(!collector.Batches().last().BudgetHit);
        QCOMPARE(older, Texts("a", 0, lineCount - 100));
    }

    void AFilterThatMatchesFindsFiveHundredLinesInOneStep() {
        QVERIFY(WriteFile(Path(), Numbered("a", 0, 6000)));
        RunningReader reader(Options());
        Collector collector(&*reader, true);
        Start(reader, false);
        QTRY_COMPARE_WITH_TIMEOUT(collector.Batches().size(), 1, TIMEOUT_MS);
        LogFilter filter;
        // Only the lines of level F: one in five.
        filter.MinLevel = Level::Fatal;
        LoadOlder(reader, filter);
        QTRY_COMPARE_WITH_TIMEOUT(collector.Batches().size(), 2, TIMEOUT_MS);
        const LogBatch& batch = collector.Batches().at(1);
        int matching = 0;
        for (const LogLine& line : batch.Lines) {
            matching += filter.Matches(line) ? 1 : 0;
        }
        QCOMPARE(matching, 500);
        QVERIFY(!batch.BudgetHit);
        QVERIFY(batch.OlderLeft);
    }

    void TheFilesMayBeMissingAndAppearLater() {
        RunningReader reader(Options());
        Collector collector(&*reader, true);
        Start(reader, true);
        QTRY_COMPARE_WITH_TIMEOUT(collector.Batches().size(), 1, TIMEOUT_MS);
        QVERIFY(collector.Batches().at(0).Lines.empty());
        QVERIFY(!collector.Batches().at(0).OlderLeft);

        // The file is made and then written: a poll between the two sees an
        // empty file, so the lines are waited for, not a batch.
        QVERIFY(WriteFile(Path("roostd.log"), Numbered("d", 0, 3)));
        QTRY_COMPARE_WITH_TIMEOUT(LinesFrom(collector, 1), Texts("d", 0, 3),
                                  TIMEOUT_MS);
        QCOMPARE(collector.Batches().at(1).Lines.front().Origin,
                 Source::Roostd);
    }

    void AppendedLinesComeWhileShownAndAHalfLineWaits() {
        QVERIFY(WriteFile(Path(), Numbered("a", 0, 10)));
        RunningReader reader(Options());
        Collector collector(&*reader, true);
        QSignalSpy polled(&*reader, &LogReader::Polled);
        Start(reader, true);
        QTRY_COMPARE_WITH_TIMEOUT(collector.Batches().size(), 1, TIMEOUT_MS);

        QVERIFY(AppendFile(Path(), Numbered("a", 10, 3)));
        QTRY_COMPARE_WITH_TIMEOUT(collector.Batches().size(), 2, TIMEOUT_MS);
        QCOMPARE(collector.Batches().at(1).Kind, LogBatch::Type::Live);
        QCOMPARE(TextsOf(collector.Batches().at(1)), Texts("a", 10, 3));

        // Half of a line: not a line yet.
        const QByteArray last = Numbered("a", 13, 1);
        QVERIFY(AppendFile(Path(), last.left(30)));
        AfterTwoPolls(polled);
        QCOMPARE(collector.Batches().size(), 2);
        QVERIFY(AppendFile(Path(), last.mid(30)));
        QTRY_COMPARE_WITH_TIMEOUT(collector.Batches().size(), 3, TIMEOUT_MS);
        QCOMPARE(TextsOf(collector.Batches().at(2)), Texts("a", 13, 1));
    }

    void ARotationFinishesTheOldFileThenReadsTheNewOneFromZero() {
        QVERIFY(WriteFile(Path(), Numbered("a", 0, 600)));
        RunningReader reader(Options());
        Collector collector(&*reader, true);
        Start(reader, true);
        QTRY_COMPARE_WITH_TIMEOUT(collector.Batches().size(), 1, TIMEOUT_MS);

        // Lines written to the old file, which is then renamed, and a new file.
        QVERIFY(AppendFile(Path(), Numbered("a", 600, 2)));
        QCOMPARE(::rename(QFile::encodeName(Path()).constData(),
                          QFile::encodeName(Path("roost.log.1")).constData()),
                 0);
        QVERIFY(WriteFile(Path(), Numbered("a", 602, 3)));

        QStringList live;
        const auto collect = [&] {
            live.clear();
            for (int i = 1; i < collector.Batches().size(); ++i) {
                live += TextsOf(collector.Batches().at(i));
            }
            return live.size();
        };
        QTRY_VERIFY_WITH_TIMEOUT(collect() >= 5, TIMEOUT_MS);
        QCOMPARE(live, Texts("a", 600, 5));

        // The older lines are in the file that is now `.1`, not read again.
        LoadOlder(reader);
        QTRY_VERIFY_WITH_TIMEOUT(
            collector.Batches().last().Kind == LogBatch::Type::Older,
            TIMEOUT_MS);
        QCOMPARE(TextsOf(collector.Batches().last()), Texts("a", 0, 100));
        QVERIFY(!collector.Batches().last().OlderLeft);
    }

    // A running window keeps writing to the file it has open, which is `.1`
    // once another window has started and rotated the log
    // (docs/design/04-protocol.md): its lines must still reach the panel.
    void TheFileThatWasRotatedAwayIsFollowedWhileItIsDotOne() {
        QVERIFY(WriteFile(Path(), Numbered("a", 0, 10)));
        QFile window(Path());
        QVERIFY(window.open(QIODevice::WriteOnly | QIODevice::Append));
        RunningReader reader(Options());
        Collector collector(&*reader, true);
        Start(reader, true);
        QTRY_COMPARE_WITH_TIMEOUT(collector.Batches().size(), 1, TIMEOUT_MS);

        // Another window starts: the log is rotated, and it makes a new one.
        QVERIFY(roost::RotateLog(Path()).has_value());
        QVERIFY(WriteFile(Path(), Numbered("b", 0, 2)));
        QTRY_COMPARE_WITH_TIMEOUT(LinesFrom(collector, 1), Texts("b", 0, 2),
                                  TIMEOUT_MS);

        // The first window writes to its file, now `.1`.
        QCOMPARE(window.write(Numbered("a", 10, 3)),
                 qint64(Numbered("a", 10, 3).size()));
        QVERIFY(window.flush());
        QTRY_COMPARE_WITH_TIMEOUT(LinesFrom(collector, 1),
                                  Texts("b", 0, 2) + Texts("a", 10, 3),
                                  TIMEOUT_MS);

        // And the new file goes on as before.
        QVERIFY(AppendFile(Path(), Numbered("b", 2, 1)));
        QTRY_COMPARE_WITH_TIMEOUT(
            LinesFrom(collector, 1),
            Texts("b", 0, 2) + Texts("a", 10, 3) + Texts("b", 2, 1),
            TIMEOUT_MS);

        // A second rotation replaces `.1`: the file of the first window is not
        // followed any more. Before the new file is there the path leads
        // nowhere, so it is the file at `.1` that tells.
        QVERIFY(roost::RotateLog(Path()).has_value());
        const qsizetype seen = collector.Batches().size();
        QSignalSpy polled(&*reader, &LogReader::Polled);
        AfterTwoPolls(polled);
        QCOMPARE(window.write(Numbered("a", 13, 1)),
                 qint64(Numbered("a", 13, 1).size()));
        QVERIFY(window.flush());
        AfterTwoPolls(polled);
        QCOMPARE(collector.Batches().size(), seen);
        QVERIFY(WriteFile(Path(), Numbered("c", 0, 1)));
        QTRY_COMPARE_WITH_TIMEOUT(LinesFrom(collector, seen), Texts("c", 0, 1),
                                  TIMEOUT_MS);

        // The window that was new is `.1` now: it is followed.
        QFile second(Path("roost.log.1"));
        QVERIFY(second.open(QIODevice::WriteOnly | QIODevice::Append));
        QVERIFY(second.write(Numbered("b", 3, 1)) > 0);
        QVERIFY(second.flush());
        QTRY_VERIFY_WITH_TIMEOUT(
            LinesFrom(collector, seen).contains(TextOf("b", 3)), TIMEOUT_MS);
        QVERIFY(!LinesFrom(collector, seen).contains(TextOf("a", 13)));
    }

    // A window rotates the log when it starts, so the panel of a new window
    // starts after a rotation: the older window goes on writing to `.1`, and
    // those lines must arrive, while what `.1` had at the start is history.
    void ADotOneThatIsThereAtTheStartIsFollowed() {
        QVERIFY(WriteFile(Path(), Numbered("a", 0, 10)));
        QFile window(Path());
        QVERIFY(window.open(QIODevice::WriteOnly | QIODevice::Append));
        QVERIFY(roost::RotateLog(Path()).has_value());
        QVERIFY(WriteFile(Path(), Numbered("b", 20, 2)));
        RunningReader reader(Options());
        Collector collector(&*reader, true);
        Start(reader, true);
        QTRY_COMPARE_WITH_TIMEOUT(collector.Batches().size(), 1, TIMEOUT_MS);
        // Both files are history, in order of time.
        QCOMPARE(TextsOf(collector.Batches().at(0)),
                 Texts("a", 0, 10) + Texts("b", 20, 2));

        QCOMPARE(window.write(Numbered("a", 30, 3)),
                 qint64(Numbered("a", 30, 3).size()));
        QVERIFY(window.flush());
        QTRY_COMPARE_WITH_TIMEOUT(LinesFrom(collector, 1), Texts("a", 30, 3),
                                  TIMEOUT_MS);
        QCOMPARE(collector.Batches().at(1).Kind, LogBatch::Type::Live);
        // Only the lines that were written after the start.
        QCOMPARE(collector.Batches().size(), 2);
    }

    // The window shown again after a long hidden stretch starts over, and goes
    // on following `.1`.
    void ADotOneIsFollowedAfterTheReaderStartsOver() {
        QVERIFY(WriteFile(Path(), Numbered("a", 0, 10)));
        QFile window(Path());
        QVERIFY(window.open(QIODevice::WriteOnly | QIODevice::Append));
        LogReaderOptions options = Options();
        options.ChunkBytes = 4096;
        options.ScanBudgetBytes = 64 * 1024;
        options.PollMs = 3600 * 1000;
        RunningReader reader(options);
        Collector collector(&*reader, true);
        QSignalSpy polled(&*reader, &LogReader::Polled);
        Start(reader, true);
        QTRY_COMPARE_WITH_TIMEOUT(collector.Batches().size(), 1, TIMEOUT_MS);

        // The log is rotated under the reader: it follows `.1` from now on.
        QVERIFY(roost::RotateLog(Path()).has_value());
        QVERIFY(WriteFile(Path(), Numbered("b", 20, 2)));
        SetShown(reader, false);
        SetShown(reader, true);
        QTRY_COMPARE_WITH_TIMEOUT(collector.Batches().size(), 2, TIMEOUT_MS);
        QCOMPARE(TextsOf(collector.Batches().at(1)), Texts("b", 20, 2));

        // More than the budget while hidden: it starts over.
        SetShown(reader, false);
        const QByteArray flood = Numbered("b", 22, 3000);
        QVERIFY(flood.size() > options.ScanBudgetBytes);
        QVERIFY(AppendFile(Path(), flood));
        SetShown(reader, true);
        QTRY_COMPARE_WITH_TIMEOUT(collector.Batches().size(), 3, TIMEOUT_MS);
        QCOMPARE(collector.Batches().at(2).Kind, LogBatch::Type::Initial);

        // The old window writes to `.1` still.
        QCOMPARE(window.write(Numbered("a", 30, 2)),
                 qint64(Numbered("a", 30, 2).size()));
        QVERIFY(window.flush());
        SetShown(reader, false);
        SetShown(reader, true);
        QTRY_COMPARE_WITH_TIMEOUT(collector.Batches().size(), 4, TIMEOUT_MS);
        QCOMPARE(collector.Batches().at(3).Kind, LogBatch::Type::Live);
        QCOMPARE(TextsOf(collector.Batches().at(3)), Texts("a", 30, 2));
    }

    // What the old window wrote to `.1` is newer than the start of the new
    // file: one poll has both, and the batch is in order of time, across two
    // sources too.
    void ALiveBatchOfTheTwoFilesAndTwoSourcesIsInOrderOfTime() {
        QVERIFY(WriteFile(Path(), Numbered("a", 0, 10)));
        QVERIFY(WriteFile(Path("roostd.log"), Numbered("d", 0, 10)));
        QFile window(Path());
        QVERIFY(window.open(QIODevice::WriteOnly | QIODevice::Append));
        LogReaderOptions options = Options();
        options.PollMs = 3600 * 1000;
        RunningReader reader(options);
        Collector collector(&*reader, true);
        Start(reader, false);
        QTRY_COMPARE_WITH_TIMEOUT(collector.Batches().size(), 1, TIMEOUT_MS);

        QVERIFY(roost::RotateLog(Path()).has_value());
        QVERIFY(WriteFile(Path(), Numbered("b", 20, 2) + Numbered("b", 30, 1)));
        QCOMPARE(window.write(Numbered("a", 25, 2)),
                 qint64(Numbered("a", 25, 2).size()));
        QVERIFY(window.flush());
        QVERIFY(AppendFile(Path("roostd.log"), Numbered("d", 22, 2)));
        SetShown(reader, true);
        QTRY_COMPARE_WITH_TIMEOUT(collector.Batches().size(), 2, TIMEOUT_MS);
        QCOMPARE(TextsOf(collector.Batches().at(1)),
                 Texts("b", 20, 2) + Texts("d", 22, 2) + Texts("a", 25, 2) +
                     Texts("b", 30, 1));
    }

    // More was written while hidden than a first page: the reader does not
    // read it all on show, it starts over at the end of the files.
    void MoreThanAPageWrittenWhileHiddenIsSkippedToTheEnd() {
        QVERIFY(WriteFile(Path(), Numbered("a", 0, 10)));
        LogReaderOptions options = Options();
        options.ChunkBytes = 4096;
        options.ScanBudgetBytes = 64 * 1024;
        RunningReader reader(options);
        Collector collector(&*reader, true);
        Start(reader, false);
        QTRY_COMPARE_WITH_TIMEOUT(collector.Batches().size(), 1, TIMEOUT_MS);
        const quint64 before = collector.Batches().at(0).BytesRead;

        const QByteArray flood = Numbered("a", 10, 3000);
        QVERIFY(flood.size() > options.ScanBudgetBytes);
        QVERIFY(AppendFile(Path(), flood));
        SetShown(reader, true);
        QTRY_COMPARE_WITH_TIMEOUT(collector.Batches().size(), 2, TIMEOUT_MS);
        const LogBatch& batch = collector.Batches().at(1);
        QCOMPARE(batch.Kind, LogBatch::Type::Initial);
        QCOMPARE(TextsOf(batch), Texts("a", 2510, 500));
        QVERIFY(batch.OlderLeft);
        // What was read is the page, not the whole append.
        QVERIFY2(batch.BytesRead - before < quint64(flood.size()) / 2,
                 qPrintable(QString::number(batch.BytesRead - before)));

        // It follows the end of the file from there, and goes back from it.
        QVERIFY(AppendFile(Path(), Numbered("a", 3010, 2)));
        QTRY_COMPARE_WITH_TIMEOUT(collector.Batches().size(), 3, TIMEOUT_MS);
        QCOMPARE(collector.Batches().at(2).Kind, LogBatch::Type::Live);
        QCOMPARE(TextsOf(collector.Batches().at(2)), Texts("a", 3010, 2));
        LoadOlder(reader);
        QTRY_COMPARE_WITH_TIMEOUT(collector.Batches().size(), 4, TIMEOUT_MS);
        QCOMPARE(TextsOf(collector.Batches().at(3)).last(), TextOf("a", 2509));
    }

    // The model drops lines that the reader has handed out: it tells where the
    // oldest one it kept is, and the next page goes on from there.
    void AResumeGoesBackBeforeTheOldestLineTheModelKept() {
        QVERIFY(WriteFile(Path(), Numbered("a", 0, 100)));
        LogReaderOptions options = Options();
        options.PageLines = 20;
        RunningReader reader(options);
        Collector collector(&*reader, true);
        Start(reader, false);
        QTRY_COMPARE_WITH_TIMEOUT(collector.Batches().size(), 1, TIMEOUT_MS);
        const LogBatch& first = collector.Batches().at(0);
        QCOMPARE(TextsOf(first), Texts("a", 80, 20));

        // The model kept only the newest 5 of them: the line a95 and on.
        const LogLine& kept = first.Lines.at(15);
        QCOMPARE(kept.Text, TextOf("a", 95));
        LogResume resume;
        resume.Sources[static_cast<size_t>(Source::Roost)] = {
            LogResume::Kind::Line, kept.File, kept.Offset, kept.OrderMs};
        QMetaObject::invokeMethod(&*reader, &LogReader::LoadOlder,
                                  Qt::QueuedConnection, LogFilter{}, 20,
                                  resume);
        QTRY_COMPARE_WITH_TIMEOUT(collector.Batches().size(), 2, TIMEOUT_MS);
        QCOMPARE(TextsOf(collector.Batches().at(1)), Texts("a", 75, 20));
    }

    void AFileThatGotShorterIsReadAgainFromZero() {
        QVERIFY(WriteFile(Path(), Numbered("a", 0, 10)));
        RunningReader reader(Options());
        Collector collector(&*reader, true);
        Start(reader, true);
        QTRY_COMPARE_WITH_TIMEOUT(collector.Batches().size(), 1, TIMEOUT_MS);

        // O_TRUNC and the write are two steps: a poll between them reports the
        // truncation with no lines, the next one the lines. So the lines are
        // waited for, and the truncation is read from any batch.
        QVERIFY(WriteFile(Path(), Numbered("b", 0, 3)));
        QTRY_COMPARE_WITH_TIMEOUT(LinesFrom(collector, 1), Texts("b", 0, 3),
                                  TIMEOUT_MS);
        bool roostTruncated = false;
        for (int i = 1; i < collector.Batches().size(); ++i) {
            const LogBatch& batch = collector.Batches().at(i);
            roostTruncated =
                roostTruncated ||
                !batch.Truncated[static_cast<size_t>(Source::Roost)].empty();
            QVERIFY(
                batch.Truncated[static_cast<size_t>(Source::Roostd)].empty());
        }
        QVERIFY(roostTruncated);
    }

    // The new file got shorter while `.1` is followed: only the lines of the
    // new file that wait to be sent go, those of `.1` stay.
    void ATruncationTakesOutOnlyTheLinesOfThatFileFromWhatWaits() {
        QVERIFY(WriteFile(Path(), Numbered("a", 0, 10)));
        QFile window(Path());
        QVERIFY(window.open(QIODevice::WriteOnly | QIODevice::Append));
        LogReaderOptions options = Options();
        options.PollMs = 3600 * 1000;
        RunningReader reader(options);
        // The first batch is not acknowledged: what follows waits and joins.
        Collector collector(&*reader, false);
        QSignalSpy polled(&*reader, &LogReader::Polled);
        Start(reader, true);
        QTRY_COMPARE_WITH_TIMEOUT(collector.Batches().size(), 1, TIMEOUT_MS);

        // A rotation, a new file, and a line of the old window in `.1`.
        QVERIFY(roost::RotateLog(Path()).has_value());
        QVERIFY(WriteFile(Path(), Numbered("b", 20, 2)));
        QCOMPARE(window.write(Numbered("a", 30, 2)),
                 qint64(Numbered("a", 30, 2).size()));
        QVERIFY(window.flush());
        SetShown(reader, false);
        SetShown(reader, true);
        QTRY_COMPARE_WITH_TIMEOUT(polled.count(), 1, TIMEOUT_MS);

        // The new file gets shorter, by a poll of its own.
        QVERIFY(WriteFile(Path(), Numbered("c", 40, 1)));
        SetShown(reader, false);
        SetShown(reader, true);
        QTRY_COMPARE_WITH_TIMEOUT(polled.count(), 2, TIMEOUT_MS);

        collector.Acknowledge();
        QTRY_COMPARE_WITH_TIMEOUT(collector.Batches().size(), 2, TIMEOUT_MS);
        const LogBatch& batch = collector.Batches().at(1);
        QCOMPARE(TextsOf(batch), Texts("a", 30, 2) + Texts("c", 40, 1));
        QCOMPARE(batch.Truncated[static_cast<size_t>(Source::Roost)].size(),
                 size_t(1));
    }

    void NothingIsPolledOrReadWhileHidden() {
        QVERIFY(WriteFile(Path(), Numbered("a", 0, 10)));
        RunningReader reader(Options());
        Collector collector(&*reader, true);
        QSignalSpy polled(&*reader, &LogReader::Polled);
        Start(reader, false);
        QTRY_COMPARE_WITH_TIMEOUT(collector.Batches().size(), 1, TIMEOUT_MS);

        QVERIFY(AppendFile(Path(), Numbered("a", 10, 2)));
        reader.Sync();
        QCOMPARE(reader->Polls(), quint64(0));
        QVERIFY(!reader->Polling());
        QCOMPARE(polled.count(), 0);
        QCOMPARE(collector.Batches().size(), 1);
        const quint64 read = reader->BytesRead();

        // Shown: it catches up at once.
        SetShown(reader, true);
        QTRY_COMPARE_WITH_TIMEOUT(collector.Batches().size(), 2, TIMEOUT_MS);
        QCOMPARE(TextsOf(collector.Batches().at(1)), Texts("a", 10, 2));
        QVERIFY(reader->BytesRead() > read);

        reader.Sync();
        QVERIFY(reader->Polling());

        // Hidden again: what is written now stays unread.
        SetShown(reader, false);
        reader.Sync();
        QVERIFY(!reader->Polling());
        const quint64 polls = reader->Polls();
        const quint64 readAfter = reader->BytesRead();
        QVERIFY(AppendFile(Path(), Numbered("a", 12, 2)));
        reader.Sync();
        QCOMPARE(reader->Polls(), polls);
        QCOMPARE(reader->BytesRead(), readAfter);
        QCOMPARE(collector.Batches().size(), 2);

        SetShown(reader, true);
        QTRY_COMPARE_WITH_TIMEOUT(collector.Batches().size(), 3, TIMEOUT_MS);
        QCOMPARE(TextsOf(collector.Batches().at(2)), Texts("a", 12, 2));
    }

    void OnlyOneBatchIsInFlightAndWhatComesMeanwhileJoinsTheNext() {
        QVERIFY(WriteFile(Path(), Numbered("a", 0, 10)));
        RunningReader reader(Options());
        Collector collector(&*reader, false);
        QSignalSpy polled(&*reader, &LogReader::Polled);
        Start(reader, true);
        QTRY_COMPARE_WITH_TIMEOUT(collector.Batches().size(), 1, TIMEOUT_MS);

        // The first batch is not acknowledged: nothing else is sent.
        QVERIFY(AppendFile(Path(), Numbered("a", 10, 1)));
        AfterTwoPolls(polled);
        QVERIFY(AppendFile(Path(), Numbered("a", 11, 1)));
        AfterTwoPolls(polled);
        QCOMPARE(collector.Batches().size(), 1);

        collector.Acknowledge();
        QTRY_COMPARE_WITH_TIMEOUT(collector.Batches().size(), 2, TIMEOUT_MS);
        QCOMPARE(TextsOf(collector.Batches().at(1)), Texts("a", 10, 2));
        // And again one in flight.
        QVERIFY(AppendFile(Path(), Numbered("a", 12, 1)));
        AfterTwoPolls(polled);
        QCOMPARE(collector.Batches().size(), 2);
    }

    void BatchesGoOutNoMoreOftenThanTheInterval() {
        QVERIFY(WriteFile(Path(), Numbered("a", 0, 10)));
        LogReaderOptions options = Options();
        options.PollMs = 10;
        options.BatchMs = 200;
        RunningReader reader(options);
        // Recorded in the reader's thread, when the batch goes out.
        std::mutex mutex;
        std::vector<std::chrono::steady_clock::time_point> sent;
        QObject::connect(
            &*reader, &LogReader::BatchReady, &*reader,
            [&](const LogBatch&) {
                std::lock_guard lock(mutex);
                sent.push_back(std::chrono::steady_clock::now());
            },
            Qt::DirectConnection);
        Collector collector(&*reader, true);
        Start(reader, true);
        QTRY_COMPARE_WITH_TIMEOUT(collector.Batches().size(), 1, TIMEOUT_MS);
        for (int i = 0; i < 2; ++i) {
            QVERIFY(AppendFile(Path(), Numbered("a", 10 + i, 1)));
            QTRY_COMPARE_WITH_TIMEOUT(collector.Batches().size(), 2 + i,
                                      TIMEOUT_MS);
        }
        std::lock_guard lock(mutex);
        QCOMPARE(sent.size(), size_t(3));
        for (size_t i = 1; i < sent.size(); ++i) {
            const auto gap =
                std::chrono::duration_cast<std::chrono::milliseconds>(
                    sent[i] - sent[i - 1]);
            QVERIFY2(gap.count() >= 195,
                     qPrintable(QString::number(gap.count())));
        }
    }

    void AFloodOfLinesIsCutToTheNewestOnes() {
        QVERIFY(WriteFile(Path(), Numbered("a", 0, 10)));
        LogReaderOptions options = Options();
        options.MaxLines = 100;
        RunningReader reader(options);
        Collector collector(&*reader, true);
        // Hidden, so that the whole append is read by the one poll of the show.
        Start(reader, false);
        QTRY_COMPARE_WITH_TIMEOUT(collector.Batches().size(), 1, TIMEOUT_MS);
        QVERIFY(AppendFile(Path(), Numbered("a", 10, 1000)));
        SetShown(reader, true);
        QTRY_COMPARE_WITH_TIMEOUT(collector.Batches().size(), 2, TIMEOUT_MS);
        QCOMPARE(TextsOf(collector.Batches().at(1)), Texts("a", 910, 100));
    }
};

QTEST_GUILESS_MAIN(LogReaderTest)
#include "logs_reader_test.moc"
