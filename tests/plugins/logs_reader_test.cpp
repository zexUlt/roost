// The reader of the log plugin on real files in a temporary directory, in a
// thread of its own as the model runs it: the first page from the end of the
// files, older pages across `.1`, the budget of a narrow filter, and, while
// shown, appends, a rotation, a truncation, the one batch in flight and the
// interval between batches. Nothing here is a mock of the reader: it reads the
// files the test writes.

#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

#include <unistd.h>

#include <chrono>
#include <memory>
#include <mutex>
#include <vector>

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
                              Qt::QueuedConnection, filter, 20000);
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

    // Two polls that ended after this call: the first may have started before
    // the files changed, the second did not.
    static void AfterTwoPolls(QSignalSpy& polled) {
        polled.clear();
        QTRY_VERIFY_WITH_TIMEOUT(polled.count() >= 2, TIMEOUT_MS);
    }

private slots:
    void init() {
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

        QVERIFY(WriteFile(Path("roostd.log"), Numbered("d", 0, 3)));
        QTRY_COMPARE_WITH_TIMEOUT(collector.Batches().size(), 2, TIMEOUT_MS);
        QCOMPARE(TextsOf(collector.Batches().at(1)), Texts("d", 0, 3));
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

    void AFileThatGotShorterIsReadAgainFromZero() {
        QVERIFY(WriteFile(Path(), Numbered("a", 0, 10)));
        RunningReader reader(Options());
        Collector collector(&*reader, true);
        Start(reader, true);
        QTRY_COMPARE_WITH_TIMEOUT(collector.Batches().size(), 1, TIMEOUT_MS);

        QVERIFY(WriteFile(Path(), Numbered("b", 0, 3)));
        QTRY_COMPARE_WITH_TIMEOUT(collector.Batches().size(), 2, TIMEOUT_MS);
        const LogBatch& batch = collector.Batches().at(1);
        QVERIFY(batch.Truncated[static_cast<int>(Source::Roost)]);
        QVERIFY(!batch.Truncated[static_cast<int>(Source::Roostd)]);
        QCOMPARE(TextsOf(batch), Texts("b", 0, 3));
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
