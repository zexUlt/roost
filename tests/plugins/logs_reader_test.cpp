// The reader of the log plugin on real files in a temporary directory, in a
// thread of its own as the model runs it: the first batch from the end of the
// files across `.1` up to the ring, and, while shown, appends, a rotation, a
// truncation, the start over after a long hidden stretch, the one batch in
// flight and the interval between batches. Nothing here is a mock of the
// reader: it reads the files the test writes.

#include <QRegularExpression>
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

    // A poll that started after this call, so after the files changed, has
    // ended: Polls counts a poll when it starts, and the reader's thread starts
    // the next one only when the last has ended. The count is an atomic of the
    // reader: a QSignalSpy on the reader would be filled in its thread while
    // the test reads it in this one.
    static void AfterTwoPolls(RunningReader& reader) {
        const quint64 polls = reader->Polls();
        QTRY_VERIFY_WITH_TIMEOUT(reader->Polls() >= polls + 2, TIMEOUT_MS);
    }

    // A reader with the default options that is shown after the files gained
    // exactly RESET_BACKLOG_BYTES + `over` bytes (lines of 1000 characters and
    // one that makes up the rest): the second batch must be of kind
    // `expected`. `over` 0 is the threshold itself, which is read on.
    void ShowAfterABacklogOf(int over, LogBatch::Type expected) {
        QCOMPARE(RESET_BACKLOG_BYTES, qint64(8 * 1024 * 1024));
        QVERIFY(WriteFile(Path(), Numbered("a", 0, 10)));
        RunningReader reader(Options());
        Collector collector(&*reader, true);
        Start(reader, false);
        QTRY_COMPARE_WITH_TIMEOUT(collector.Batches().size(), 1, TIMEOUT_MS);

        // The size of a line is its text plus a fixed prefix.
        const qint64 overhead = Long("b", 10, 1, 1000).size() - 1000;
        const qint64 target = RESET_BACKLOG_BYTES + over;
        QByteArray backlog;
        int count = 0;
        while (backlog.size() + (1000 + overhead) + (overhead + 20) <= target) {
            backlog += Long("b", 10 + count, 1, 1000);
            ++count;
        }
        backlog +=
            Long("b", 10 + count, 1, int(target - backlog.size() - overhead));
        ++count;
        QCOMPARE(qint64(backlog.size()), target);
        QVERIFY(AppendFile(Path(), backlog));
        SetShown(reader, true);
        QTRY_VERIFY_WITH_TIMEOUT(collector.Batches().size() >= 2, TIMEOUT_MS);
        QCOMPARE(collector.Batches().at(1).Kind, expected);
        if (expected == LogBatch::Type::Live) {
            // Every line of it, none lost.
            QCOMPARE(collector.Batches().at(1).Lines.size(), size_t(count));
        }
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

    void TheInitialBatchIsTheNewestLinesUpToTheRingFromTheEnd() {
        QVERIFY(WriteFile(Path(), Numbered("a", 0, 1200)));
        const qint64 size = QFileInfo(Path()).size();
        LogReaderOptions options = Options();
        options.ChunkBytes = 4096;
        options.MaxLines = 500;
        RunningReader reader(options);
        Collector collector(&*reader, true);
        Start(reader, false);
        QTRY_COMPARE_WITH_TIMEOUT(collector.Batches().size(), 1, TIMEOUT_MS);

        const LogBatch& batch = collector.Batches().at(0);
        QCOMPARE(batch.Kind, LogBatch::Type::Initial);
        QCOMPARE(TextsOf(batch), Texts("a", 700, 500));
        // From the end: not the whole file.
        QVERIFY2(qint64(batch.BytesRead) < size * 3 / 4,
                 qPrintable(QString::number(batch.BytesRead)));
        QCOMPARE(batch.Lines.front().Pid, qint64(4242));
        QCOMPARE(batch.Lines.front().Origin, Source::Roost);
    }

    // No first page and no paging after it: the first batch is as much as the
    // ring holds, of both files and of the `.1` of the one that was rotated,
    // merged by time; what is older than the ring is not in it.
    void TheInitialBatchFillsTheRingFromBothFilesAndDotOne() {
        QCOMPARE(RING_LINES, 20000);
        // roost: lines 0..5999 in `.1`, 6000..11999 in the file; roostd:
        // 12000..23999. The newest 20000 are 4000..23999.
        QVERIFY(WriteFile(Path("roost.log.1"), Numbered("a", 0, 6000)));
        QVERIFY(WriteFile(Path(), Numbered("a", 6000, 6000)));
        QVERIFY(WriteFile(Path("roostd.log"), Numbered("d", 12000, 12000)));
        RunningReader reader(Options());
        Collector collector(&*reader, true);
        Start(reader, false);
        QTRY_COMPARE_WITH_TIMEOUT(collector.Batches().size(), 1, TIMEOUT_MS);

        const LogBatch& batch = collector.Batches().at(0);
        QCOMPARE(batch.Kind, LogBatch::Type::Initial);
        QCOMPARE(batch.Lines.size(), size_t(RING_LINES));
        QCOMPARE(batch.Lines.front().Text, TextOf("a", 4000));
        QCOMPARE(batch.Lines.front().Origin, Source::Roost);
        QCOMPARE(batch.Lines.back().Text, TextOf("d", 23999));
        QCOMPARE(batch.Lines.back().Origin, Source::Roostd);
        QCOMPARE(TextsOf(batch),
                 Texts("a", 4000, 8000) + Texts("d", 12000, 12000));
    }

    // The two files interleave in time: the newest 20000 of both together, not
    // 20000 of each.
    void TheRingIsFilledByTimeAcrossTheTwoFiles() {
        QByteArray roost;
        QByteArray roostd;
        for (int n = 0; n < 30000; ++n) {
            (n % 2 == 0 ? roost : roostd) +=
                LineAt(n, 'I', QStringLiteral("test"), TextOf("x", n));
        }
        QVERIFY(WriteFile(Path(), roost));
        QVERIFY(WriteFile(Path("roostd.log"), roostd));
        RunningReader reader(Options());
        Collector collector(&*reader, true);
        Start(reader, false);
        QTRY_COMPARE_WITH_TIMEOUT(collector.Batches().size(), 1, TIMEOUT_MS);
        QCOMPARE(TextsOf(collector.Batches().at(0)), Texts("x", 10000, 20000));
    }

    // The ring is bounded by the text too: long lines fill it before 20 000 of
    // them are there. The newest lines stay, none is cut.
    void LongLinesFillTheRingByBytesNotByLines() {
        constexpr int chars = 1000;
        QVERIFY(WriteFile(Path(), Long("a", 0, 3000, chars)));
        LogReaderOptions options = Options();
        options.MaxTextBytes = 1024 * 1024;
        RunningReader reader(options);
        Collector collector(&*reader, true);
        Start(reader, false);
        QTRY_COMPARE_WITH_TIMEOUT(collector.Batches().size(), 1, TIMEOUT_MS);

        const LogBatch& batch = collector.Batches().at(0);
        QCOMPARE(batch.Kind, LogBatch::Type::Initial);
        qint64 bytes = 0;
        for (const LogLine& line : batch.Lines) {
            bytes += TextBytes(line);
        }
        const qint64 perLine = TextBytes(batch.Lines.back());
        // As many of the newest lines as fit, and not one more.
        QCOMPARE(qint64(batch.Lines.size()), options.MaxTextBytes / perLine);
        QVERIFY(bytes <= options.MaxTextBytes);
        QVERIFY(bytes + perLine > options.MaxTextBytes);
        QVERIFY(batch.Lines.size() < size_t(RING_LINES));
        const int first = 3000 - int(batch.Lines.size());
        QCOMPARE(batch.Lines.front().Text, LongTextOf("a", first, chars));
        QCOMPARE(batch.Lines.back().Text, LongTextOf("a", 2999, chars));
        // From the end: the files are not read through.
        QVERIFY2(qint64(batch.BytesRead) < QFileInfo(Path()).size() / 2,
                 qPrintable(QString::number(batch.BytesRead)));
    }

    // The default bound, with the longest lines a backend can write (64 KiB):
    // the ring is a hundred-odd lines, 16 MiB, not 20 000 lines of 64 KiB.
    void LinesOf64KiBFillTheDefaultRingByBytes() {
        QCOMPARE(RING_TEXT_BYTES, qint64(16 * 1024 * 1024));
        constexpr int chars = 64 * 1024;
        QVERIFY(WriteFile(Path("roostd.log"), Long("d", 0, 300, chars)));
        RunningReader reader(Options());
        Collector collector(&*reader, true);
        Start(reader, false);
        QTRY_COMPARE_WITH_TIMEOUT(collector.Batches().size(), 1, TIMEOUT_MS);

        const LogBatch& batch = collector.Batches().at(0);
        const qint64 perLine = TextBytes(batch.Lines.back());
        QCOMPARE(qint64(batch.Lines.size()), RING_TEXT_BYTES / perLine);
        QCOMPARE(batch.Lines.back().Text, LongTextOf("d", 299, chars));
        // Only what is kept was read, and one block more.
        QVERIFY2(qint64(batch.BytesRead) <
                     qint64(batch.Lines.size() + 2) * (chars + 100),
                 qPrintable(QString::number(batch.BytesRead)));
    }

    // Live lines are cut to the bound too: the batch that a poll hands out
    // holds the newest of what was appended, in bytes as well as in lines.
    void LiveLongLinesAreKeptUnderTheTextBound() {
        QVERIFY(WriteFile(Path(), Numbered("a", 0, 5)));
        LogReaderOptions options = Options();
        options.MaxTextBytes = 1024 * 1024;
        options.PollMs = 3600 * 1000;
        RunningReader reader(options);
        Collector collector(&*reader, true);
        Start(reader, false);
        QTRY_COMPARE_WITH_TIMEOUT(collector.Batches().size(), 1, TIMEOUT_MS);

        constexpr int chars = 1000;
        QVERIFY(AppendFile(Path(), Long("b", 10, 3000, chars)));
        SetShown(reader, true);
        QTRY_VERIFY_WITH_TIMEOUT(collector.Batches().size() >= 2, TIMEOUT_MS);
        const LogBatch& batch = collector.Batches().at(1);
        QCOMPARE(batch.Kind, LogBatch::Type::Live);
        qint64 bytes = 0;
        for (const LogLine& line : batch.Lines) {
            bytes += TextBytes(line);
        }
        QVERIFY2(bytes <= options.MaxTextBytes,
                 qPrintable(QString::number(bytes)));
        QVERIFY(batch.Lines.size() < 3000);
        QCOMPARE(batch.Lines.back().Text, LongTextOf("b", 3009, chars));
    }

    // The first read can be stopped from outside, between blocks: the barrier
    // holds the reader in its first block until the thread is asked to stop,
    // and then it reads no more of a file that has hundreds of blocks and
    // hands nothing out.
    void TheFirstReadStopsWhenTheThreadIsAskedTo() {
        QVERIFY(WriteFile(Path(), Numbered("a", 0, 40000)));
        QVERIFY(QFileInfo(Path()).size() > 200 * 4096);
        FirstBlockBarrier barrier;
        LogReaderOptions options = Options();
        options.ChunkBytes = 4096;
        // The ring would take the whole file.
        options.MaxLines = 1000000;
        options.MaxTextBytes = qint64(1) << 40;
        options.OnBlock = barrier.Hook();
        RunningReader reader(options);
        Collector collector(&*reader, true);
        Start(reader, false);
        QTRY_VERIFY_WITH_TIMEOUT(barrier.Waiting.load(), TIMEOUT_MS);

        reader.Interrupt();
        reader.Sync();
        QCoreApplication::processEvents();
        QCOMPARE(barrier.Blocks.load(), 1);
        QVERIFY(collector.Batches().isEmpty());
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
        QCOMPARE(TextsOf(batch), Texts("x", 0, 600));
        for (size_t i = 0; i < batch.Lines.size(); ++i) {
            QCOMPARE(batch.Lines[i].Origin,
                     i % 2 == 0 ? Source::Roost : Source::Roostd);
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

    void TheInitialBatchCrossesIntoTheRotatedFileAtOffsetZero() {
        QVERIFY(WriteFile(Path(), Numbered("a", 500, 100)));
        // The last line of the rotated file has no newline: it is whole.
        QByteArray rotated = Numbered("a", 0, 500);
        rotated.chop(1);
        QVERIFY(WriteFile(Path("roost.log.1"), rotated));
        RunningReader reader(Options());
        Collector collector(&*reader, true);
        Start(reader, false);
        QTRY_COMPARE_WITH_TIMEOUT(collector.Batches().size(), 1, TIMEOUT_MS);
        // 500 lines of `.1`, then 100 of this file.
        QCOMPARE(TextsOf(collector.Batches().at(0)), Texts("a", 0, 600));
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
    }

    void TheFilesMayBeMissingAndAppearLater() {
        RunningReader reader(Options());
        Collector collector(&*reader, true);
        Start(reader, true);
        QTRY_COMPARE_WITH_TIMEOUT(collector.Batches().size(), 1, TIMEOUT_MS);
        QVERIFY(collector.Batches().at(0).Lines.empty());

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
        Start(reader, true);
        QTRY_COMPARE_WITH_TIMEOUT(collector.Batches().size(), 1, TIMEOUT_MS);

        QVERIFY(AppendFile(Path(), Numbered("a", 10, 3)));
        QTRY_COMPARE_WITH_TIMEOUT(collector.Batches().size(), 2, TIMEOUT_MS);
        QCOMPARE(collector.Batches().at(1).Kind, LogBatch::Type::Live);
        QCOMPARE(TextsOf(collector.Batches().at(1)), Texts("a", 10, 3));

        // Half of a line: not a line yet.
        const QByteArray last = Numbered("a", 13, 1);
        QVERIFY(AppendFile(Path(), last.left(30)));
        AfterTwoPolls(reader);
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
    }

    // A running window keeps writing to the file it has open, which is `.1`
    // once another window has started and rotated the log
    // (design.md §4): its lines must still reach the panel.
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
        AfterTwoPolls(reader);
        QCOMPARE(window.write(Numbered("a", 13, 1)),
                 qint64(Numbered("a", 13, 1).size()));
        QVERIFY(window.flush());
        AfterTwoPolls(reader);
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
        options.ResetBacklogBytes = 64 * 1024;
        options.PollMs = 3600 * 1000;
        RunningReader reader(options);
        Collector collector(&*reader, true);
        Start(reader, true);
        QTRY_COMPARE_WITH_TIMEOUT(collector.Batches().size(), 1, TIMEOUT_MS);

        // The log is rotated under the reader: it follows `.1` from now on.
        QVERIFY(roost::RotateLog(Path()).has_value());
        QVERIFY(WriteFile(Path(), Numbered("b", 20, 2)));
        SetShown(reader, false);
        SetShown(reader, true);
        QTRY_COMPARE_WITH_TIMEOUT(collector.Batches().size(), 2, TIMEOUT_MS);
        QCOMPARE(TextsOf(collector.Batches().at(1)), Texts("b", 20, 2));

        // More than the threshold while hidden: it starts over.
        SetShown(reader, false);
        const QByteArray flood = Numbered("b", 22, 3000);
        QVERIFY(flood.size() > options.ResetBacklogBytes);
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

    // More was written while hidden than the threshold of the reset: the
    // reader does not read it all on show, it starts over at the end of the
    // files, with the newest lines up to the ring.
    void MoreThanTheResetThresholdWrittenWhileHiddenStartsOverAtTheEnd() {
        QVERIFY(WriteFile(Path(), Numbered("a", 0, 10)));
        LogReaderOptions options = Options();
        options.ChunkBytes = 4096;
        options.ResetBacklogBytes = 64 * 1024;
        options.MaxLines = 500;
        RunningReader reader(options);
        Collector collector(&*reader, true);
        Start(reader, false);
        QTRY_COMPARE_WITH_TIMEOUT(collector.Batches().size(), 1, TIMEOUT_MS);
        const quint64 before = collector.Batches().at(0).BytesRead;

        const QByteArray flood = Numbered("a", 10, 3000);
        QVERIFY(flood.size() > options.ResetBacklogBytes);
        QVERIFY(AppendFile(Path(), flood));
        SetShown(reader, true);
        QTRY_COMPARE_WITH_TIMEOUT(collector.Batches().size(), 2, TIMEOUT_MS);
        const LogBatch& batch = collector.Batches().at(1);
        QCOMPARE(batch.Kind, LogBatch::Type::Initial);
        QCOMPARE(TextsOf(batch), Texts("a", 2510, 500));
        // What was read is the ring, not the whole append.
        QVERIFY2(batch.BytesRead - before < quint64(flood.size()) / 2,
                 qPrintable(QString::number(batch.BytesRead - before)));

        // It follows the end of the file from there.
        QVERIFY(AppendFile(Path(), Numbered("a", 3010, 2)));
        QTRY_COMPARE_WITH_TIMEOUT(collector.Batches().size(), 3, TIMEOUT_MS);
        QCOMPARE(collector.Batches().at(2).Kind, LogBatch::Type::Live);
        QCOMPARE(TextsOf(collector.Batches().at(2)), Texts("a", 3010, 2));
    }

    // The same append under the threshold is read through as live lines.
    void LessThanTheResetThresholdWrittenWhileHiddenIsReadThrough() {
        QVERIFY(WriteFile(Path(), Numbered("a", 0, 10)));
        LogReaderOptions options = Options();
        options.ChunkBytes = 4096;
        options.ResetBacklogBytes = 1024 * 1024;
        RunningReader reader(options);
        Collector collector(&*reader, true);
        Start(reader, false);
        QTRY_COMPARE_WITH_TIMEOUT(collector.Batches().size(), 1, TIMEOUT_MS);

        const QByteArray flood = Numbered("a", 10, 3000);
        QVERIFY(flood.size() < options.ResetBacklogBytes);
        QVERIFY(AppendFile(Path(), flood));
        SetShown(reader, true);
        QTRY_COMPARE_WITH_TIMEOUT(collector.Batches().size(), 2, TIMEOUT_MS);
        QCOMPARE(collector.Batches().at(1).Kind, LogBatch::Type::Live);
        QCOMPARE(TextsOf(collector.Batches().at(1)), Texts("a", 10, 3000));
    }

    // The default threshold is 8 MiB of what the files gained while hidden: a
    // backlog of exactly that is read on, one byte more starts over.
    void ABacklogOfExactlyTheDefaultResetThresholdIsReadOn() {
        ShowAfterABacklogOf(0, LogBatch::Type::Live);
    }

    void ABacklogOfOneByteOverTheDefaultResetThresholdStartsOver() {
        ShowAfterABacklogOf(1, LogBatch::Type::Initial);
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
        reader.Sync();
        QCOMPARE(reader->Polls(), quint64(1));

        // The new file gets shorter, by a poll of its own.
        QVERIFY(WriteFile(Path(), Numbered("c", 40, 1)));
        SetShown(reader, false);
        SetShown(reader, true);
        reader.Sync();
        QCOMPARE(reader->Polls(), quint64(2));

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
        Start(reader, false);
        QTRY_COMPARE_WITH_TIMEOUT(collector.Batches().size(), 1, TIMEOUT_MS);

        QVERIFY(AppendFile(Path(), Numbered("a", 10, 2)));
        reader.Sync();
        QCOMPARE(reader->Polls(), quint64(0));
        QVERIFY(!reader->Polling());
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
        Start(reader, true);
        QTRY_COMPARE_WITH_TIMEOUT(collector.Batches().size(), 1, TIMEOUT_MS);

        // The first batch is not acknowledged: nothing else is sent.
        QVERIFY(AppendFile(Path(), Numbered("a", 10, 1)));
        AfterTwoPolls(reader);
        QVERIFY(AppendFile(Path(), Numbered("a", 11, 1)));
        AfterTwoPolls(reader);
        QCOMPARE(collector.Batches().size(), 1);

        collector.Acknowledge();
        QTRY_COMPARE_WITH_TIMEOUT(collector.Batches().size(), 2, TIMEOUT_MS);
        QCOMPARE(TextsOf(collector.Batches().at(1)), Texts("a", 10, 2));
        // And again one in flight.
        QVERIFY(AppendFile(Path(), Numbered("a", 12, 1)));
        AfterTwoPolls(reader);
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

    // A line over the whole text bound is cut to it, not left out together
    // with everything older: the newest line shows.
    void ALineOverTheTextBoundIsCutAndShowsInTheFirstBatch() {
        QVERIFY(WriteFile(
            Path(), Numbered("a", 0, 100) + Long("big", 100, 1, 600 * 1024)));
        LogReaderOptions options = Options();
        options.MaxTextBytes = 1024 * 1024;
        RunningReader reader(options);
        Collector collector(&*reader, true);
        Start(reader, false);
        QTRY_COMPARE_WITH_TIMEOUT(collector.Batches().size(), 1, TIMEOUT_MS);

        const LogBatch& batch = collector.Batches().at(0);
        QVERIFY(!batch.Lines.empty());
        QVERIFY(batch.Lines.back().Text.startsWith(TextOf("big", 100)));
        qint64 bytes = 0;
        for (const LogLine& line : batch.Lines) {
            bytes += TextBytes(line);
        }
        QVERIFY2(bytes <= options.MaxTextBytes,
                 qPrintable(QString::number(bytes)));
        // Cut, not dropped: it is most of the bound.
        QVERIFY(TextBytes(batch.Lines.back()) > options.MaxTextBytes / 2);
    }

    // The same for a line that is appended: the batch of the poll holds it.
    void ALiveLineOverTheTextBoundIsCutAndComes() {
        QVERIFY(WriteFile(Path(), Numbered("a", 0, 5)));
        LogReaderOptions options = Options();
        options.MaxTextBytes = 1024 * 1024;
        RunningReader reader(options);
        Collector collector(&*reader, true);
        Start(reader, false);
        QTRY_COMPARE_WITH_TIMEOUT(collector.Batches().size(), 1, TIMEOUT_MS);

        QVERIFY(AppendFile(Path(), Long("big", 10, 1, 600 * 1024)));
        SetShown(reader, true);
        QTRY_VERIFY_WITH_TIMEOUT(collector.Batches().size() >= 2, TIMEOUT_MS);
        const LogBatch& batch = collector.Batches().at(1);
        QCOMPARE(batch.Kind, LogBatch::Type::Live);
        QCOMPARE(batch.Lines.size(), size_t(1));
        QVERIFY(batch.Lines.back().Text.startsWith(TextOf("big", 10)));
        QVERIFY(TextBytes(batch.Lines.back()) <= options.MaxTextBytes);
        QVERIFY(TextBytes(batch.Lines.back()) > options.MaxTextBytes / 2);
    }

    // The memory of one read of a big append is bounded by the text bound, not
    // by the size of the append: the run of lines is cut to the ring when it
    // holds twice that (here 1.2 MB of text against a bound of 64 KiB).
    void AReadOfALargeAppendHoldsNoMoreThanTwiceTheTextBound() {
        QVERIFY(WriteFile(Path(), Numbered("a", 0, 5)));
        LogReaderOptions options = Options();
        options.ChunkBytes = 4096;
        options.MaxTextBytes = 64 * 1024;
        RunningReader reader(options);
        Collector collector(&*reader, true);
        Start(reader, false);
        QTRY_COMPARE_WITH_TIMEOUT(collector.Batches().size(), 1, TIMEOUT_MS);

        QVERIFY(AppendFile(Path(), Long("b", 10, 600, 1000)));
        SetShown(reader, true);
        QTRY_VERIFY_WITH_TIMEOUT(collector.Batches().size() >= 2, TIMEOUT_MS);
        QVERIFY(reader->PeakRunBytes() > 0);
        QVERIFY2(reader->PeakRunBytes() <= 2 * options.MaxTextBytes,
                 qPrintable(QString::number(reader->PeakRunBytes())));
    }

    // A GUI that does not acknowledge a batch for long: what waits is merged
    // with each next poll and kept to the ring, so the batch that finally goes
    // out is under the text bound, with the newest lines.
    void AWaitingBatchStaysUnderTheTextBoundAsPollsMergeIntoIt() {
        QVERIFY(WriteFile(Path(), Numbered("a", 0, 5)));
        LogReaderOptions options = Options();
        options.MaxTextBytes = 128 * 1024;
        options.PollMs = 3600 * 1000;
        RunningReader reader(options);
        Collector collector(&*reader, false);
        Start(reader, false);
        QTRY_COMPARE_WITH_TIMEOUT(collector.Batches().size(), 1, TIMEOUT_MS);

        // The first batch is not acknowledged: each poll joins the waiting one.
        int next = 10;
        for (int step = 0; step < 4; ++step) {
            SetShown(reader, false);
            QVERIFY(AppendFile(Path(), Long("b", next, 50, 1000)));
            SetShown(reader, true);
            // The poll of the show has run when the thread gets to this.
            reader.Sync();
            next += 50;
        }
        collector.Acknowledge();
        QTRY_VERIFY_WITH_TIMEOUT(collector.Batches().size() >= 2, TIMEOUT_MS);
        const LogBatch& batch = collector.Batches().at(1);
        QCOMPARE(batch.Kind, LogBatch::Type::Live);
        qint64 bytes = 0;
        for (const LogLine& line : batch.Lines) {
            bytes += TextBytes(line);
        }
        QVERIFY2(bytes <= options.MaxTextBytes,
                 qPrintable(QString::number(bytes)));
        QCOMPARE(batch.Lines.back().Text, LongTextOf("b", next - 1, 1000));
    }
};

QTEST_GUILESS_MAIN(LogReaderTest)
#include "logs_reader_test.moc"
