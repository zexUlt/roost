#include "logs/qml_types/log_model.hpp"

#include <QMetaObject>

#include <algorithm>
#include <utility>

namespace roost::logs {

namespace {

Level FilterLevel(const QString& letter) { return LevelFromLetter(letter); }

}  // namespace

LogModel::LogModel(QObject* parent) : QAbstractListModel(parent) {
    qRegisterMetaType<LogBatch>();
    Thread_.setObjectName(QStringLiteral("roost-log-reader"));
}

LogModel::~LogModel() {
    // The reader is deleted by the thread when it finishes. A first read that
    // is still going stops between blocks instead of being waited for.
    Thread_.requestInterruption();
    Thread_.quit();
    Thread_.wait();
}

void LogModel::SetReaderOptions(const LogReaderOptions& options) {
    if (Reader_ == nullptr) {
        ReaderOptions_ = options;
    }
}

int LogModel::rowCount(const QModelIndex& parent) const {
    return parent.isValid() ? 0 : static_cast<int>(Visible_.size());
}

QVariant LogModel::data(const QModelIndex& index, int role) const {
    if (!index.isValid() || index.row() < 0 || index.row() >= rowCount()) {
        return {};
    }
    const LogLine& line = Line(Visible_[static_cast<size_t>(index.row())]);
    switch (role) {
        case TimeRole:
            return line.TimeMs < 0
                       ? QVariant()
                       : QVariant(QDateTime::fromMSecsSinceEpoch(line.TimeMs));
        case PidRole:
            return line.Pid;
        case LevelRole:
            return LevelLetter(line.Severity);
        case SourceRole:
            return SourceName(line.Origin);
        case CategoryRole:
            return line.Category;
        case TextRole:
            return line.Text;
        default:
            return {};
    }
}

QHash<int, QByteArray> LogModel::roleNames() const {
    return {
        {TimeRole, "time"},         {PidRole, "pid"},
        {LevelRole, "level"},       {SourceRole, "source"},
        {CategoryRole, "category"}, {TextRole, "text"},
    };
}

void LogModel::setDirectory(const QString& directory) {
    if (directory == Directory_) {
        return;
    }
    Directory_ = directory;
    emit directoryChanged();
    MaybeStart();
}

void LogModel::setShown(bool shown) {
    if (shown == Shown_) {
        return;
    }
    Shown_ = shown;
    emit shownChanged();
    if (Reader_ != nullptr) {
        QMetaObject::invokeMethod(Reader_, &LogReader::SetShown,
                                  Qt::QueuedConnection, shown);
    } else {
        MaybeStart();
    }
}

// The reader is made here and nowhere else: the first time the model is shown
// with a directory.
void LogModel::MaybeStart() {
    if (Reader_ != nullptr || !Shown_ || Directory_.isEmpty()) {
        return;
    }
    LogReaderOptions options = ReaderOptions_;
    options.Directory = Directory_;
    Reader_ = new LogReader(options);
    Reader_->moveToThread(&Thread_);
    connect(&Thread_, &QThread::finished, Reader_, &QObject::deleteLater);
    connect(Reader_, &LogReader::BatchReady, this, &LogModel::Apply,
            Qt::QueuedConnection);
    Thread_.start();
    QMetaObject::invokeMethod(Reader_, &LogReader::Start, Qt::QueuedConnection,
                              true);
    emit startedChanged();
}

void LogModel::setMinLevel(const QString& letter) {
    const Level level = FilterLevel(letter);
    if (level == Filter_.MinLevel) {
        return;
    }
    Filter_.MinLevel = level;
    ApplyFilter();
    emit minLevelChanged();
}

QString LogModel::source() const {
    return Filter_.HasOrigin ? SourceName(Filter_.Origin) : QString();
}

void LogModel::setSource(const QString& source) {
    bool has = false;
    Source origin = Source::Roost;
    if (source == SourceName(Source::Roost)) {
        has = true;
    } else if (source == SourceName(Source::Roostd)) {
        has = true;
        origin = Source::Roostd;
    }
    if (has == Filter_.HasOrigin && (!has || origin == Filter_.Origin)) {
        return;
    }
    Filter_.HasOrigin = has;
    Filter_.Origin = origin;
    ApplyFilter();
    emit sourceChanged();
}

void LogModel::setCategory(const QString& category) {
    if (category == Filter_.Category) {
        return;
    }
    Filter_.Category = category;
    ApplyFilter();
    emit categoryChanged();
}

void LogModel::setText(const QString& text) {
    if (text == Filter_.Text) {
        return;
    }
    Filter_.Text = text;
    ApplyFilter();
    emit textChanged();
}

QStringList LogModel::categories() const { return CategoryList_; }

void LogModel::Note(const LogLine& line) {
    TextBytes_ += TextBytes(line);
    if (!line.Category.isEmpty()) {
        ++Categories_[line.Category];
    }
}

void LogModel::Forget(const LogLine& line) {
    TextBytes_ -= TextBytes(line);
    if (line.Category.isEmpty()) {
        return;
    }
    const auto it = Categories_.find(line.Category);
    if (it != Categories_.end() && --it.value() <= 0) {
        Categories_.erase(it);
    }
}

void LogModel::ApplyFilter() {
    beginResetModel();
    Visible_.clear();
    for (size_t i = 0; i < Lines_.size(); ++i) {
        if (Filter_.Matches(Lines_[i])) {
            Visible_.push_back(FirstSeq_ + static_cast<std::int64_t>(i));
        }
    }
    endResetModel();
}

void LogModel::DropOldest(size_t count) {
    count = std::min(count, Lines_.size());
    if (count == 0) {
        return;
    }
    const std::int64_t limit = FirstSeq_ + static_cast<std::int64_t>(count);
    const auto end = std::ranges::lower_bound(Visible_, limit);
    const int visible = static_cast<int>(end - Visible_.begin());
    if (visible > 0) {
        beginRemoveRows({}, 0, visible - 1);
        Visible_.erase(Visible_.begin(), end);
        endRemoveRows();
    }
    for (size_t i = 0; i < count; ++i) {
        Forget(Lines_[i]);
    }
    Lines_.erase(Lines_.begin(),
                 Lines_.begin() + static_cast<std::ptrdiff_t>(count));
    FirstSeq_ = limit;
}

void LogModel::Append(std::vector<LogLine>&& lines) {
    const size_t capacity = static_cast<size_t>(ReaderOptions_.MaxLines);
    const qint64 maxBytes = ReaderOptions_.MaxTextBytes;
    TrimToRing(lines, capacity, maxBytes);
    if (lines.empty()) {
        return;
    }
    qint64 incoming = 0;
    for (const LogLine& line : lines) {
        incoming += TextBytes(line);
    }
    // The oldest lines that do not fit by count or by bytes go first.
    size_t drop = 0;
    qint64 held = TextBytes_;
    while (drop < Lines_.size() &&
           (Lines_.size() - drop + lines.size() > capacity ||
            held + incoming > maxBytes)) {
        held -= TextBytes(Lines_[drop]);
        ++drop;
    }
    DropOldest(drop);
    std::vector<std::int64_t> added;
    for (LogLine& line : lines) {
        const std::int64_t seq =
            FirstSeq_ + static_cast<std::int64_t>(Lines_.size());
        Note(line);
        if (Filter_.Matches(line)) {
            added.push_back(seq);
        }
        Lines_.push_back(std::move(line));
    }
    if (!added.empty()) {
        const int first = static_cast<int>(Visible_.size());
        beginInsertRows({}, first, first + static_cast<int>(added.size()) - 1);
        Visible_.insert(Visible_.end(), added.begin(), added.end());
        endInsertRows();
    }
}

void LogModel::Truncate(Source source, const FileKey& file) {
    beginResetModel();
    std::erase_if(Lines_, [this, source, &file](const LogLine& line) {
        if (line.Origin != source || line.File != file) {
            return false;
        }
        Forget(line);
        return true;
    });
    Visible_.clear();
    for (size_t i = 0; i < Lines_.size(); ++i) {
        if (Filter_.Matches(Lines_[i])) {
            Visible_.push_back(FirstSeq_ + static_cast<std::int64_t>(i));
        }
    }
    endResetModel();
}

void LogModel::Apply(const LogBatch& batch) {
    const int totalBefore = total();
    const QStringList categoriesBefore = CategoryList_;
    LogBatch copy = batch;
    switch (batch.Kind) {
        case LogBatch::Type::Initial: {
            beginResetModel();
            Lines_.clear();
            Visible_.clear();
            Categories_.clear();
            TextBytes_ = 0;
            FirstSeq_ = 0;
            std::vector<LogLine> lines = std::move(copy.Lines);
            TrimToRing(lines, static_cast<size_t>(ReaderOptions_.MaxLines),
                       ReaderOptions_.MaxTextBytes);
            for (LogLine& line : lines) {
                Note(line);
                if (Filter_.Matches(line)) {
                    Visible_.push_back(
                        static_cast<std::int64_t>(Lines_.size()));
                }
                Lines_.push_back(std::move(line));
            }
            endResetModel();
            Loaded_ = true;
            break;
        }
        case LogBatch::Type::Live:
            for (int i = 0; i < SOURCE_COUNT; ++i) {
                for (const FileKey& file :
                     batch.Truncated[static_cast<size_t>(i)]) {
                    Truncate(static_cast<Source>(i), file);
                }
            }
            Append(std::move(copy.Lines));
            break;
    }

    if (batch.Kind == LogBatch::Type::Initial) {
        emit loadedChanged();
    }
    if (total() != totalBefore) {
        emit totalChanged();
    }
    CategoryList_ = Categories_.keys();
    CategoryList_.sort();
    if (CategoryList_ != categoriesBefore) {
        emit categoriesChanged();
    }
    if (batch.BytesRead != BytesRead_) {
        BytesRead_ = batch.BytesRead;
        emit bytesReadChanged();
    }
    // The next batch may go out.
    if (Reader_ != nullptr) {
        QMetaObject::invokeMethod(Reader_, &LogReader::Acknowledge,
                                  Qt::QueuedConnection);
    }
    emit batchApplied();
}

}  // namespace roost::logs
