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
// roostd.log in a ring of at most RING_LINES lines and RING_TEXT_BYTES of text
// (whichever is reached first), oldest first, and a filter over it.
// The rows are the lines that pass the filter.
//
// Nothing is read, and no thread exists, until the model is shown with a
// directory set: the first `shown` = true (or the first `directory` while
// shown) creates the reader and its thread (a QThread of the model), which
// reads the newest lines, up to the ring. After that `shown` only starts and
// stops its polling: hidden, nothing is polled or read. The thread ends with
// the model. The directory is read once, when the reader is created.
//
// Lines arrive in batches from the reader, applied in the GUI thread in one
// step each: the first batch (and the one after a long hidden stretch) replaces
// the ring, new lines go at the end (the oldest drop out of a full ring), a
// truncated file takes its lines out. Nothing older than the ring is loaded.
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
    // Whether the first batch has been applied.
    Q_PROPERTY(bool loaded READ loaded NOTIFY loadedChanged)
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

    // The reader's numbers (chunk, reset threshold, intervals, the ring's
    // bounds), before it starts. For tests; QML has no use for them.
    void SetReaderOptions(const LogReaderOptions& options);
    // Takes a batch as the reader's BatchReady does. For tests: a batch the
    // reader would not make (one over the ring), with no reader running.
    void Apply(const LogBatch& batch);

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
    quint64 bytesRead() const { return BytesRead_; }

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
    void bytesReadChanged();
    // A batch was applied; for tests.
    void batchApplied();

private:
    void MaybeStart();
    void ApplyFilter();
    // The sequence number of the first line in the ring; the line of
    // sequence s is Lines_[s - FirstSeq_].
    const LogLine& Line(std::int64_t seq) const {
        return Lines_[static_cast<size_t>(seq - FirstSeq_)];
    }
    void Note(const LogLine& line);
    void Forget(const LogLine& line);
    void Append(std::vector<LogLine>&& lines);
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
    quint64 BytesRead_ = 0;

    // The TextBytes of the lines in the ring.
    qint64 TextBytes_ = 0;
    std::deque<LogLine> Lines_;
    std::int64_t FirstSeq_ = 0;
    // The sequence numbers of the lines that pass the filter, ascending.
    std::deque<std::int64_t> Visible_;
    // The categories of the lines in the ring, and how many lines have each.
    QHash<QString, int> Categories_;
    QStringList CategoryList_;
};

}  // namespace roost::logs
