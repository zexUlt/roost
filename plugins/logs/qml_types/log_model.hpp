#pragma once

#include <QAbstractListModel>
#include <QDateTime>
#include <QHash>
#include <QString>
#include <QStringList>
#include <QThread>

#include <array>
#include <cstdint>
#include <deque>
#include <vector>

#include "logs/model/log_line.hpp"
#include "logs/reader/log_reader.hpp"

namespace roost::logs {

// The model of the log (module RoostLogs): the newest lines of roost.log and
// roostd.log in a ring of RING_LINES lines, oldest first, and a filter over it.
// The rows are the lines that pass the filter.
//
// Nothing is read, and no thread exists, until the model is shown with a
// directory set: the first `shown` = true (or the first `directory` while
// shown) creates the reader and its thread (a QThread of the model), which
// reads the newest page. After that `shown` only starts and stops its polling:
// hidden, nothing is polled or read. The thread ends with the model. The
// directory is read once, when the reader is created.
//
// Lines arrive in batches from the reader, applied in the GUI thread in one
// step each: new lines at the end (the oldest drop out of a full ring), older
// pages at the front by loadOlder(), a truncated file takes its lines out.
// Rows change by inserts and removes, a change of the filter is a reset.
// `categories` are those of the lines in the ring: a category goes when its
// last line leaves the ring.
class LogModel : public QAbstractListModel {
    Q_OBJECT
    // The directory of roost.log and roostd.log. Read when the reader starts.
    Q_PROPERTY(QString directory READ directory WRITE setDirectory NOTIFY
                   directoryChanged)
    // Whether the panel is on screen. The reader is created on the first true.
    Q_PROPERTY(bool shown READ shown WRITE setShown NOTIFY shownChanged)
    // Lines of at least this level: "D", "I", "W", "C" or "F". Empty: all
    // lines, those with no level (raw lines of a backend) too.
    Q_PROPERTY(
        QString minLevel READ minLevel WRITE setMinLevel NOTIFY minLevelChanged)
    // "roost", "roostd", or empty for both.
    Q_PROPERTY(QString source READ source WRITE setSource NOTIFY sourceChanged)
    // The category of the line, exactly; empty for any.
    Q_PROPERTY(
        QString category READ category WRITE setCategory NOTIFY categoryChanged)
    // A case-insensitive part of the text; empty for any.
    Q_PROPERTY(QString text READ text WRITE setText NOTIFY textChanged)
    // The categories of the lines in the ring, sorted.
    Q_PROPERTY(QStringList categories READ categories NOTIFY categoriesChanged)
    // The lines in the ring, whether or not they pass the filter.
    Q_PROPERTY(int total READ total NOTIFY totalChanged)
    // Whether the reader exists.
    Q_PROPERTY(bool started READ started NOTIFY startedChanged)
    // Whether the first page has been applied.
    Q_PROPERTY(bool loaded READ loaded NOTIFY loadedChanged)
    // There are older lines in the files and room in the ring for them.
    Q_PROPERTY(bool canLoadOlder READ canLoadOlder NOTIFY canLoadOlderChanged)
    // A page of older lines was asked for and has not come.
    Q_PROPERTY(bool loadingOlder READ loadingOlder NOTIFY loadingOlderChanged)
    // The last step of loading stopped at its scan budget with too few
    // matching lines: "load more".
    Q_PROPERTY(bool budgetHit READ budgetHit NOTIFY budgetHitChanged)
    // What the reader has read from the files, in bytes.
    Q_PROPERTY(quint64 bytesRead READ bytesRead NOTIFY bytesReadChanged)

public:
    enum Role {
        TimeRole = Qt::UserRole,
        PidRole,
        LevelRole,
        SourceRole,
        CategoryRole,
        TextRole,
    };
    Q_ENUM(Role)

    explicit LogModel(QObject* parent = nullptr);
    ~LogModel() override;

    // The reader's numbers (chunk, budget, intervals), before it starts. For
    // tests; QML has no use for them.
    void SetReaderOptions(const LogReaderOptions& options);

    int rowCount(const QModelIndex& parent = {}) const override;
    QVariant data(const QModelIndex& index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    QString directory() const { return Directory_; }
    void setDirectory(const QString& directory);
    bool shown() const { return Shown_; }
    void setShown(bool shown);
    QString minLevel() const { return LevelLetter(Filter_.MinLevel); }
    void setMinLevel(const QString& letter);
    QString source() const;
    void setSource(const QString& source);
    QString category() const { return Filter_.Category; }
    void setCategory(const QString& category);
    QString text() const { return Filter_.Text; }
    void setText(const QString& text);
    QStringList categories() const;
    int total() const { return static_cast<int>(Lines_.size()); }
    bool started() const { return Reader_ != nullptr; }
    bool loaded() const { return Loaded_; }
    bool canLoadOlder() const;
    bool loadingOlder() const { return LoadingOlder_; }
    bool budgetHit() const { return BudgetHit_; }
    quint64 bytesRead() const { return BytesRead_; }

    // Asks the reader for the next page of older lines, as many as the ring
    // has room for. Does nothing while one is on its way or when there is no
    // room or nothing older.
    Q_INVOKABLE void loadOlder();

signals:
    void directoryChanged();
    void shownChanged();
    void minLevelChanged();
    void sourceChanged();
    void categoryChanged();
    void textChanged();
    void categoriesChanged();
    void totalChanged();
    void startedChanged();
    void loadedChanged();
    void canLoadOlderChanged();
    void loadingOlderChanged();
    void budgetHitChanged();
    void bytesReadChanged();
    // A batch was applied; for tests.
    void batchApplied();

private:
    void MaybeStart();
    void Apply(const LogBatch& batch);
    void ApplyFilter();
    // The sequence number of the first line in the ring; the line of
    // sequence s is Lines_[s - FirstSeq_].
    const LogLine& Line(std::int64_t seq) const {
        return Lines_[static_cast<size_t>(seq - FirstSeq_)];
    }
    void Note(const LogLine& line);
    void Forget(const LogLine& line);
    // Notes that the line leaves the ring at its old end, with the reader
    // already past it.
    void DropFromFront(const LogLine& line);
    LogResume ResumeCursors() const;
    void Append(std::vector<LogLine>&& lines);
    void Prepend(std::vector<LogLine>&& lines);
    void DropOldest(size_t count);
    // Takes out the lines of `file`, a file of `source` that got shorter.
    void Truncate(Source source, const FileKey& file);

    QString Directory_;
    bool Shown_ = false;
    LogReaderOptions ReaderOptions_;
    LogFilter Filter_;
    QThread Thread_;
    // Lives in Thread_; deleted by it when the thread ends.
    LogReader* Reader_ = nullptr;
    bool Loaded_ = false;
    bool OlderLeft_ = false;
    bool LoadingOlder_ = false;
    bool BudgetHit_ = false;
    quint64 BytesRead_ = 0;

    std::deque<LogLine> Lines_;
    std::int64_t FirstSeq_ = 0;
    // The sequence numbers of the lines that pass the filter, ascending.
    std::deque<std::int64_t> Visible_;
    // The categories of the lines in the ring, and how many lines have each.
    QHash<QString, int> Categories_;
    QStringList CategoryList_;
    // A line of the source left the ring at its old end, or was cut from an
    // older page, after the reader handed it out: the reader's cursor of the
    // source is behind it and must go back before the next older page.
    std::array<bool, SOURCE_COUNT> Dropped_{};
};

}  // namespace roost::logs
