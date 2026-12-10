// The model of the log plugin over the real reader and real files in a
// temporary directory: nothing exists until the model is shown, the roles of a
// row, the ring of 20 000 lines that the first show fills, each filter over the
// whole ring, the start over after a long hidden stretch and what a truncated
// file takes out. A QAbstractItemModelTester watches the model through every
// case.

#include <QAbstractItemModelTester>
#include <QFile>
#include <QRegularExpression>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

#include <memory>

#include "core/log_file.hpp"
#include "logs/qml_types/log_model.hpp"
#include "plugins/logs_fixture.hpp"

using namespace roost::logs;
using namespace roost::logs::test;

namespace {

constexpr int TIMEOUT_MS = 15000;

QStringList Texts(const QString& tag, int first, int count) {
    QStringList texts;
    for (int n = first; n < first + count; ++n) {
        texts.append(TextOf(tag, n));
    }
    return texts;
}

QStringList Column(const QAbstractItemModel& model, const QByteArray& role) {
    const int id = model.roleNames().key(role);
    QStringList values;
    for (int row = 0; row < model.rowCount(); ++row) {
        values.append(model.data(model.index(row, 0), id).toString());
    }
    return values;
}

// What the rows of an unfiltered model weigh in the ring (TextBytes).
qint64 RingBytes(const QAbstractItemModel& model) {
    qint64 bytes = 0;
    const int text = model.roleNames().key("text");
    const int category = model.roleNames().key("category");
    for (int row = 0; row < model.rowCount(); ++row) {
        const QModelIndex index = model.index(row, 0);
        bytes += (model.data(index, text).toString().size() +
                  model.data(index, category).toString().size()) *
                 qint64(sizeof(QChar));
    }
    return bytes;
}

}  // namespace

class LogModelTest : public QObject {
    Q_OBJECT

    // A directory of its own for each case.
    std::unique_ptr<QTemporaryDir> Dir_;
    std::unique_ptr<LogModel> Model_;
    std::unique_ptr<QAbstractItemModelTester> Tester_;

    QString Path(const QString& name = QStringLiteral("roost.log")) const {
        return Dir_->filePath(name);
    }

    // The model over the temporary directory, not yet shown.
    LogModel& MakeModel(int maxLines = RING_LINES) {
        Model_ = std::make_unique<LogModel>();
        LogReaderOptions options;
        options.MaxLines = maxLines;
        Model_->SetReaderOptions(options);
        Model_->setDirectory(Dir_->path());
        Tester_ = std::make_unique<QAbstractItemModelTester>(
            Model_.get(),
            QAbstractItemModelTester::FailureReportingMode::QtTest);
        return *Model_;
    }

    // The model over the temporary directory with the reader's numbers.
    LogModel& MakeModelWith(const LogReaderOptions& options) {
        Model_ = std::make_unique<LogModel>();
        Model_->SetReaderOptions(options);
        Model_->setDirectory(Dir_->path());
        Tester_ = std::make_unique<QAbstractItemModelTester>(
            Model_.get(),
            QAbstractItemModelTester::FailureReportingMode::QtTest);
        return *Model_;
    }

    // The reader polls only when shown again, never by its timer: hiding and
    // showing makes the one poll, at the time the test says.
    LogModel& ShowModelPolledByHand(int maxLines) {
        LogReaderOptions options;
        options.MaxLines = maxLines;
        options.PollMs = 3600 * 1000;
        LogModel& model = MakeModelWith(options);
        model.setShown(true);
        [&] { QTRY_VERIFY_WITH_TIMEOUT(model.loaded(), TIMEOUT_MS); }();
        return model;
    }

    static void PollNow(LogModel& model) {
        model.setShown(false);
        model.setShown(true);
    }

    // Shown, and the first batch is in.
    LogModel& ShowModel(int maxLines = RING_LINES) {
        LogModel& model = MakeModel(maxLines);
        model.setShown(true);
        [&] { QTRY_VERIFY_WITH_TIMEOUT(model.loaded(), TIMEOUT_MS); }();
        return model;
    }

    // Two batches applied after this call: for "nothing changed".
    void AfterBatches(int count) {
        QSignalSpy applied(Model_.get(), &LogModel::batchApplied);
        QTRY_VERIFY_WITH_TIMEOUT(applied.count() >= count, TIMEOUT_MS);
    }

private slots:
    void init() {
        QTest::failOnWarning(
            QRegularExpression(QStringLiteral("Timers cannot be stopped")));
        Dir_ = std::make_unique<QTemporaryDir>();
        QVERIFY(Dir_->isValid());
    }

    void cleanup() {
        Tester_.reset();
        Model_.reset();
    }

    void NothingExistsUntilTheModelIsShown() {
        QVERIFY(WriteFile(Path(), Numbered("a", 0, 100)));
        LogModel& model = MakeModel();
        QVERIFY(!model.started());
        QVERIFY(!model.loaded());
        QCOMPARE(model.bytesRead(), quint64(0));
        QCOMPARE(model.rowCount(), 0);

        // A directory is not enough, nor is `shown` without one.
        LogModel bare;
        bare.setShown(true);
        QVERIFY(!bare.started());
        bare.setDirectory(Dir_->path());
        QVERIFY(bare.started());
        QTRY_VERIFY_WITH_TIMEOUT(bare.loaded(), TIMEOUT_MS);
        QCOMPARE(bare.rowCount(), 100);

        model.setShown(true);
        QVERIFY(model.started());
        QTRY_VERIFY_WITH_TIMEOUT(model.loaded(), TIMEOUT_MS);
        QVERIFY(model.bytesRead() > 0);
        QCOMPARE(model.rowCount(), 100);
    }

    void TheRolesOfARow() {
        QByteArray content = LineAt(0, 'W', QStringLiteral("test.cat"),
                                    QStringLiteral("hello\nworld"), 77);
        content = content.replace("hello\nworld", "hello\\nworld");
        content += "raw line\n";
        QVERIFY(WriteFile(Path("roostd.log"), content));
        LogModel& model = ShowModel();

        QCOMPARE(model.rowCount(), 2);
        const auto role = [&](int row, const char* name) {
            return model.data(model.index(row, 0), model.roleNames().key(name));
        };
        QCOMPARE(role(0, "time").toDateTime().toMSecsSinceEpoch(), BASE_MS);
        QCOMPARE(role(0, "pid").toLongLong(), qint64(77));
        QCOMPARE(role(0, "level").toString(), QStringLiteral("W"));
        QCOMPARE(role(0, "source").toString(), QStringLiteral("roostd"));
        QCOMPARE(role(0, "category").toString(), QStringLiteral("test.cat"));
        QCOMPARE(role(0, "text").toString(), QStringLiteral("hello\nworld"));
        // A raw line: no time, no level.
        QVERIFY(!role(1, "time").isValid());
        QCOMPARE(role(1, "level").toString(), QString());
        QCOMPARE(role(1, "text").toString(), QStringLiteral("raw line"));
        QCOMPARE(model.roleNames().size(), 6);
    }

    void TheRingDropsTheOldestLines() {
        QVERIFY(WriteFile(Path(), Numbered("a", 0, 40)));
        LogModel& model = ShowModel(50);
        QCOMPARE(model.rowCount(), 40);
        QSignalSpy removed(&model, &QAbstractItemModel::rowsRemoved);
        QSignalSpy applied(&model, &LogModel::batchApplied);

        QVERIFY(AppendFile(Path(), Numbered("a", 40, 30)));
        QTRY_COMPARE_WITH_TIMEOUT(model.total(), 50, TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Column(model, "text"), Texts("a", 20, 50),
                                  TIMEOUT_MS);
        QVERIFY(removed.count() > 0);
        QVERIFY(model.total() <= 50);
    }

    void TheRingHoldsTwentyThousandLines() {
        QCOMPARE(RING_LINES, 20000);
        QVERIFY(WriteFile(Path(), Numbered("a", 0, 10)));
        LogModel& model = ShowModel();
        // Hidden: the one poll of the show reads all that was appended.
        model.setShown(false);
        QVERIFY(AppendFile(Path(), Numbered("a", 10, 20090)));
        model.setShown(true);
        QTRY_COMPARE_WITH_TIMEOUT(model.total(), 20000, TIMEOUT_MS);
        QCOMPARE(model.rowCount(), 20000);
        QCOMPARE(model.data(model.index(0, 0), model.roleNames().key("text"))
                     .toString(),
                 TextOf("a", 100));
        QCOMPARE(
            model.data(model.index(19999, 0), model.roleNames().key("text"))
                .toString(),
            TextOf("a", 20099));
    }

    void EachFilterNarrowsTheRows() {
        // roost: 0..49 of "a", levels in turn; roostd: 50..99 of "d".
        QVERIFY(WriteFile(Path(), Numbered("a", 0, 50)));
        QVERIFY(WriteFile(Path("roostd.log"),
                          Numbered("d", 50, 50) + "a raw line of ROOSTD\n"));
        LogModel& model = ShowModel();
        QCOMPARE(model.rowCount(), 101);
        QCOMPARE(model.total(), 101);

        // Level: D I W C F, one in five each; a raw line has no level.
        model.setMinLevel(QStringLiteral("W"));
        QCOMPARE(model.rowCount(), 60);
        for (const QString& level : Column(model, "level")) {
            QVERIFY2(QStringLiteral("WCF").contains(level), qPrintable(level));
        }
        model.setMinLevel(QStringLiteral("F"));
        QCOMPARE(model.rowCount(), 20);
        model.setMinLevel(QStringLiteral("D"));
        QCOMPARE(model.rowCount(), 100);  // all but the raw line
        model.setMinLevel(QString());
        QCOMPARE(model.rowCount(), 101);
        QCOMPARE(model.total(), 101);

        // Source.
        model.setSource(QStringLiteral("roostd"));
        QCOMPARE(model.rowCount(), 51);
        for (const QString& source : Column(model, "source")) {
            QCOMPARE(source, QStringLiteral("roostd"));
        }
        model.setSource(QStringLiteral("roost"));
        QCOMPARE(model.rowCount(), 50);
        model.setSource(QStringLiteral("nonsense"));
        QCOMPARE(model.rowCount(), 101);
        QCOMPARE(model.source(), QString());

        // Category, exactly.
        model.setCategory(QStringLiteral("test.d"));
        QCOMPARE(model.rowCount(), 50);
        model.setCategory(QStringLiteral("test"));
        QCOMPARE(model.rowCount(), 0);
        model.setCategory(QString());

        // Text, without regard to case, in the text.
        model.setText(QStringLiteral("D 7"));
        QCOMPARE(Column(model, "text").size(), 10);  // d 7 and d 70..79
        model.setText(QStringLiteral("roostd"));
        QCOMPARE(Column(model, "text"),
                 (QStringList{QStringLiteral("a raw line of ROOSTD")}));
        model.setText(
            QStringLiteral("test."));  // in the category, not the text
        QCOMPARE(model.rowCount(), 0);

        // Together.
        model.setText(QStringLiteral("d 9"));
        model.setMinLevel(QStringLiteral("C"));
        model.setSource(QStringLiteral("roostd"));
        const QStringList rows = Column(model, "text");
        QVERIFY(!rows.isEmpty());
        for (const QString& row : rows) {
            QVERIFY(row.startsWith(QStringLiteral("d 9")));
        }
        QVERIFY(rows.size() < 10);
    }

    void AFilterAppliesToTheLinesThatComeLater() {
        QVERIFY(WriteFile(Path(), Numbered("a", 0, 10)));
        LogModel& model = ShowModel();
        model.setMinLevel(QStringLiteral("F"));
        QCOMPARE(model.rowCount(), 2);
        QSignalSpy inserted(&model, &QAbstractItemModel::rowsInserted);
        QVERIFY(AppendFile(Path(), Numbered("a", 10, 10)));
        QTRY_COMPARE_WITH_TIMEOUT(model.total(), 20, TIMEOUT_MS);
        QCOMPARE(Column(model, "text"),
                 (QStringList{TextOf("a", 4), TextOf("a", 9), TextOf("a", 14),
                              TextOf("a", 19)}));
        QCOMPARE(inserted.count(), 1);
    }

    void TheCategoriesSeenAreListedSorted() {
        QByteArray roost = LineAt(0, 'I', QStringLiteral("zeta"), "x");
        roost += LineAt(1, 'I', QStringLiteral("alpha"), "x");
        roost += LineAt(2, 'I', QStringLiteral("zeta"), "x");
        roost += LineAt(3, 'I', QString(), "no category");
        QVERIFY(WriteFile(Path(), roost));
        LogModel& model = ShowModel();
        QCOMPARE(model.categories(), (QStringList{QStringLiteral("alpha"),
                                                  QStringLiteral("zeta")}));
        QSignalSpy changed(&model, &LogModel::categoriesChanged);
        QVERIFY(
            AppendFile(Path(), LineAt(4, 'I', QStringLiteral("beta"), "x")));
        QTRY_COMPARE_WITH_TIMEOUT(changed.count(), 1, TIMEOUT_MS);
        QCOMPARE(model.categories(),
                 (QStringList{QStringLiteral("alpha"), QStringLiteral("beta"),
                              QStringLiteral("zeta")}));
    }

    void TheCategoriesOfLinesThatLeftTheRingAreNotListed() {
        QByteArray roost;
        for (int n = 0; n < 30; ++n) {
            roost += LineAt(n, 'I', QStringLiteral("old"), "x");
        }
        QVERIFY(WriteFile(Path(), roost));
        QVERIFY(WriteFile(Path("roostd.log"),
                          LineAt(100, 'I', QStringLiteral("gone"), "x") +
                              LineAt(101, 'I', QStringLiteral("gone"), "x")));
        LogModel& model = ShowModel(50);
        QCOMPARE(model.categories(),
                 (QStringList{QStringLiteral("gone"), QStringLiteral("old")}));

        // The ring drops the old lines and the two of `gone`: their category
        // goes with the last line.
        QByteArray fresh;
        for (int n = 30; n < 90; ++n) {
            fresh += LineAt(n, 'I', QStringLiteral("new"), "x");
        }
        QVERIFY(AppendFile(Path(), fresh));
        QTRY_COMPARE_WITH_TIMEOUT(model.categories(),
                                  (QStringList{QStringLiteral("new")}),
                                  TIMEOUT_MS);

        // A file that got shorter takes its lines, and their categories, out.
        QVERIFY(WriteFile(Path("roostd.log"),
                          LineAt(0, 'I', QStringLiteral("again"), "x")));
        QTRY_COMPARE_WITH_TIMEOUT(
            model.categories(),
            (QStringList{QStringLiteral("again"), QStringLiteral("new")}),
            TIMEOUT_MS);
        QVERIFY(WriteFile(Path(), LineAt(0, 'I', QStringLiteral("last"), "x")));
        QTRY_COMPARE_WITH_TIMEOUT(
            model.categories(),
            (QStringList{QStringLiteral("again"), QStringLiteral("last")}),
            TIMEOUT_MS);
    }

    // More was written while hidden than the threshold of the reset: the ring
    // is replaced by the newest lines of the files (a reset of the model), not
    // read through and appended.
    void MoreThanTheResetThresholdWrittenWhileHiddenReplacesTheRing() {
        QVERIFY(WriteFile(Path(), Numbered("a", 0, 10)));
        LogReaderOptions options;
        options.ResetBacklogBytes = 32 * 1024;
        options.ChunkBytes = 4096;
        options.MaxLines = 500;
        // No poll but the one of showing: the append cannot be read in parts
        // as Live lines by a poll between the hiding and the showing.
        options.PollMs = 3600 * 1000;
        LogModel& model = MakeModelWith(options);
        model.setShown(true);
        QTRY_VERIFY_WITH_TIMEOUT(model.loaded(), TIMEOUT_MS);
        QCOMPARE(model.rowCount(), 10);

        QSignalSpy resets(&model, &QAbstractItemModel::modelReset);
        model.setShown(false);
        QVERIFY(AppendFile(Path(), Numbered("a", 10, 3000)));
        model.setShown(true);
        // Not the 3010 lines: the newest of them up to the ring, in place of
        // what the model had.
        QTRY_COMPARE_WITH_TIMEOUT(Column(model, "text"), Texts("a", 2510, 500),
                                  TIMEOUT_MS);
        QCOMPARE(resets.count(), 1);
    }

    // The same append under the threshold is read through: the rows come in at
    // the end, with no reset.
    void LessThanTheResetThresholdWrittenWhileHiddenIsAppended() {
        QVERIFY(WriteFile(Path(), Numbered("a", 0, 10)));
        LogReaderOptions options;
        options.PollMs = 3600 * 1000;
        LogModel& model = MakeModelWith(options);
        model.setShown(true);
        QTRY_VERIFY_WITH_TIMEOUT(model.loaded(), TIMEOUT_MS);

        QSignalSpy resets(&model, &QAbstractItemModel::modelReset);
        model.setShown(false);
        QVERIFY(AppendFile(Path(), Numbered("a", 10, 3000)));
        model.setShown(true);
        QTRY_COMPARE_WITH_TIMEOUT(model.total(), 3010, TIMEOUT_MS);
        QCOMPARE(Column(model, "text"), Texts("a", 0, 3010));
        QCOMPARE(resets.count(), 0);
    }

    // No first page and no paging: the first show fills the ring from both
    // files and the `.1` of the one that was rotated, and what is older than
    // the ring is not in the model.
    void TheFirstShowFillsTheRingFromBothFilesAndDotOne() {
        // roost: 0..5999 in `.1`, 6000..11999 in the file; roostd:
        // 12000..23999. The newest 20000 are 4000..23999.
        QVERIFY(WriteFile(Path("roost.log.1"), Numbered("a", 0, 6000)));
        QVERIFY(WriteFile(Path(), Numbered("a", 6000, 6000)));
        QVERIFY(WriteFile(Path("roostd.log"), Numbered("d", 12000, 12000)));
        LogModel& model = ShowModel();
        QCOMPARE(model.total(), RING_LINES);
        QCOMPARE(model.rowCount(), RING_LINES);
        const QStringList texts = Column(model, "text");
        QCOMPARE(texts.first(), TextOf("a", 4000));
        QCOMPARE(texts.last(), TextOf("d", 23999));
        QVERIFY(!texts.contains(TextOf("a", 3999)));
        QVERIFY(!texts.contains(TextOf("a", 0)));
        QCOMPARE(texts, Texts("a", 4000, 8000) + Texts("d", 12000, 12000));
    }

    // The ring is bounded by the text too: the first show of long lines holds
    // the newest of them up to the bound, not 20 000 lines.
    void LongLinesFillTheRingByBytesNotByLines() {
        constexpr int chars = 1000;
        QVERIFY(WriteFile(Path(), Long("a", 0, 3000, chars)));
        LogReaderOptions options;
        options.MaxTextBytes = 1024 * 1024;
        LogModel& model = MakeModelWith(options);
        model.setShown(true);
        QTRY_VERIFY_WITH_TIMEOUT(model.loaded(), TIMEOUT_MS);

        QVERIFY(model.total() < 3000);
        QVERIFY(model.total() > 400);
        const qint64 bytes = RingBytes(model);
        QVERIFY2(bytes <= options.MaxTextBytes,
                 qPrintable(QString::number(bytes)));
        // One more line would not fit.
        QVERIFY(bytes + (chars + 6) * 2 > options.MaxTextBytes);
        const QStringList texts = Column(model, "text");
        QCOMPARE(texts.last(), LongTextOf("a", 2999, chars));
        QCOMPARE(texts.first(), LongTextOf("a", 3000 - model.total(), chars));
    }

    // Lines that arrive live keep the ring under the bound: the oldest go out
    // as the new ones come in, by bytes before the 20 000 lines are there.
    void LiveLongLinesKeepTheRingUnderTheTextBound() {
        constexpr int chars = 1000;
        QVERIFY(WriteFile(Path(), Long("a", 0, 300, chars)));
        LogReaderOptions options;
        options.MaxTextBytes = 1024 * 1024;
        options.PollMs = 3600 * 1000;
        LogModel& model = MakeModelWith(options);
        model.setShown(true);
        QTRY_VERIFY_WITH_TIMEOUT(model.loaded(), TIMEOUT_MS);
        QCOMPARE(model.total(), 300);

        int next = 300;
        for (int step = 0; step < 4; ++step) {
            model.setShown(false);
            QVERIFY(AppendFile(Path(), Long("a", next, 300, chars)));
            model.setShown(true);
            next += 300;
            QTRY_COMPARE_WITH_TIMEOUT(Column(model, "text").last(),
                                      LongTextOf("a", next - 1, chars),
                                      TIMEOUT_MS);
            const qint64 bytes = RingBytes(model);
            QVERIFY2(bytes <= options.MaxTextBytes,
                     qPrintable(QString::number(bytes)));
        }
        // 1200 lines were written, the ring cannot hold them.
        QVERIFY(model.total() < 1200);
        QVERIFY(model.total() > 400);
        QCOMPARE(Column(model, "text").first(),
                 LongTextOf("a", next - model.total(), chars));
    }

    // The probe of the issue: a hundred ordinary lines, then one line over the
    // whole bound. The model is not empty and its newest row is that line, cut.
    void ALineOverTheTextBoundIsCutAndTheModelKeepsTheNewest() {
        QVERIFY(WriteFile(
            Path(), Numbered("a", 0, 100) + Long("big", 100, 1, 600 * 1024)));
        LogReaderOptions options;
        options.MaxTextBytes = 1024 * 1024;
        options.PollMs = 3600 * 1000;
        LogModel& model = MakeModelWith(options);
        model.setShown(true);
        QTRY_VERIFY_WITH_TIMEOUT(model.loaded(), TIMEOUT_MS);
        QVERIFY(model.total() > 0);
        QVERIFY(Column(model, "text").last().startsWith(TextOf("big", 100)));
        QVERIFY(RingBytes(model) <= options.MaxTextBytes);

        // And the same line appended while the ring is full.
        model.setShown(false);
        QVERIFY(AppendFile(Path(), Long("big", 101, 1, 600 * 1024)));
        model.setShown(true);
        QTRY_VERIFY_WITH_TIMEOUT(
            Column(model, "text").last().startsWith(TextOf("big", 101)),
            TIMEOUT_MS);
        QVERIFY(RingBytes(model) <= options.MaxTextBytes);
    }

    // An Initial batch is cut to the ring by the model too, not only by the
    // reader that made it.
    void AnInitialBatchIsCutToTheRingByCountAndByBytes() {
        LogReaderOptions options;
        options.MaxLines = 3;
        options.MaxTextBytes = 1024;
        LogModel& model = MakeModelWith(options);

        const auto lineOf = [](int n, int chars) {
            LogLine line;
            line.Text = LongTextOf("x", n, chars);
            line.OrderMs = n;
            return line;
        };
        LogBatch batch;
        batch.Kind = LogBatch::Type::Initial;
        for (int n = 0; n < 5; ++n) {
            batch.Lines.push_back(lineOf(n, 10));
        }
        model.Apply(batch);
        QCOMPARE(Column(model, "text"),
                 (QStringList{LongTextOf("x", 2, 10), LongTextOf("x", 3, 10),
                              LongTextOf("x", 4, 10)}));

        // 400 characters are 800 bytes: only the newest of them fits.
        batch.Lines.clear();
        for (int n = 0; n < 3; ++n) {
            batch.Lines.push_back(lineOf(n, 400));
        }
        model.Apply(batch);
        QCOMPARE(Column(model, "text"), (QStringList{LongTextOf("x", 2, 400)}));
    }

    // The window closes (or the plugin reloads) right after the first show: the
    // model does not wait for the whole first read. The barrier holds the
    // reader in its first block until the model asks its thread to stop; a
    // model that does not ask lets it read the whole file (after the deadline
    // of the barrier).
    void TheModelGoingAwayStopsTheFirstRead() {
        QVERIFY(WriteFile(Path(), Numbered("a", 0, 40000)));
        QVERIFY(QFileInfo(Path()).size() > 200 * 4096);
        FirstBlockBarrier barrier;
        LogReaderOptions options;
        options.ChunkBytes = 4096;
        options.MaxLines = 1000000;
        options.MaxTextBytes = qint64(1) << 40;
        options.OnBlock = barrier.Hook();
        LogModel& model = MakeModelWith(options);
        model.setShown(true);
        QTRY_VERIFY_WITH_TIMEOUT(barrier.Waiting.load(), TIMEOUT_MS);

        Tester_.reset();
        Model_.reset();
        QCOMPARE(barrier.Blocks.load(), 1);
    }

    // The lines that were on "older pages" when there was paging are in the
    // ring, so a filter finds them.
    void AFilterSeesLinesThatWouldHaveBeenOnOlderPages() {
        QVERIFY(WriteFile(Path(), Numbered("a", 0, 1200)));
        LogModel& model = ShowModel();
        QCOMPARE(model.total(), 1200);

        // Only the lines of level F: one in five, from the whole file.
        model.setMinLevel(QStringLiteral("F"));
        QCOMPARE(model.rowCount(), 240);
        QCOMPARE(Column(model, "text").first(), TextOf("a", 4));
        for (const QString& level : Column(model, "level")) {
            QCOMPARE(level, QStringLiteral("F"));
        }
        model.setMinLevel(QString());

        // A text that is in the first lines of the file only: a7, a70..a79,
        // a700..a799.
        model.setText(QStringLiteral("a 7"));
        QCOMPARE(model.rowCount(), 111);
        QCOMPARE(Column(model, "text").first(), TextOf("a", 7));
        model.setText(QString());
        QCOMPARE(model.rowCount(), 1200);
    }

    void AFileThatGotShorterTakesItsLinesOutOfTheModel() {
        QVERIFY(WriteFile(Path(), Numbered("a", 0, 30)));
        QVERIFY(WriteFile(Path("roostd.log"), Numbered("d", 0, 5)));
        LogModel& model = ShowModel();
        QCOMPARE(model.rowCount(), 35);

        QVERIFY(WriteFile(Path(), Numbered("b", 0, 2)));
        QTRY_COMPARE_WITH_TIMEOUT(model.total(), 7, TIMEOUT_MS);
        QStringList expected = Texts("d", 0, 5) + Texts("b", 0, 2);
        QStringList actual = Column(model, "text");
        expected.sort();
        actual.sort();
        QCOMPARE(actual, expected);
    }

    // The log was rotated and a window still writes to `.1`; the new file then
    // gets shorter: its lines go, those of `.1` stay.
    void ATruncatedFileTakesOutOnlyItsOwnLinesNotThoseOfDotOne() {
        QVERIFY(WriteFile(Path(), Numbered("a", 0, 10)));
        QFile window(Path());
        QVERIFY(window.open(QIODevice::WriteOnly | QIODevice::Append));
        LogModel& model = ShowModelPolledByHand(100);
        QCOMPARE(model.total(), 10);

        QVERIFY(roost::RotateLog(Path()).has_value());
        QVERIFY(WriteFile(Path(), Numbered("b", 20, 2)));
        QCOMPARE(window.write(Numbered("a", 30, 2)),
                 qint64(Numbered("a", 30, 2).size()));
        QVERIFY(window.flush());
        PollNow(model);
        QTRY_COMPARE_WITH_TIMEOUT(model.total(), 14, TIMEOUT_MS);

        QVERIFY(WriteFile(Path(), Numbered("c", 40, 1)));
        PollNow(model);
        QTRY_COMPARE_WITH_TIMEOUT(
            Column(model, "text"),
            Texts("a", 0, 10) + Texts("a", 30, 2) + Texts("c", 40, 1),
            TIMEOUT_MS);
    }

    void HiddenAndShownAgainTheModelCatchesUp() {
        QVERIFY(WriteFile(Path(), Numbered("a", 0, 10)));
        LogModel& model = ShowModel();
        model.setShown(false);
        QVERIFY(AppendFile(Path(), Numbered("a", 10, 5)));
        model.setShown(true);
        QTRY_COMPARE_WITH_TIMEOUT(model.rowCount(), 15, TIMEOUT_MS);
        QCOMPARE(Column(model, "text"), Texts("a", 0, 15));
    }
};

QTEST_GUILESS_MAIN(LogModelTest)
#include "logs_model_test.moc"
