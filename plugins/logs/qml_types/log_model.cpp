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
    qRegisterMetaType<LogFilter>();
    qRegisterMetaType<LogResume>();
    Thread_.setObjectName(QStringLiteral("roost-log-reader"));
}

LogModel::~LogModel() {
    // The reader is deleted by the thread when it finishes.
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

bool LogModel::canLoadOlder() const {
    return Reader_ != nullptr && Loaded_ && OlderLeft_ &&
           static_cast<int>(Lines_.size()) < ReaderOptions_.MaxLines;
}

void LogModel::loadOlder() {
    if (!canLoadOlder() || LoadingOlder_) {
        return;
    }
    LoadingOlder_ = true;
    emit loadingOlderChanged();
    const int room = ReaderOptions_.MaxLines - static_cast<int>(Lines_.size());
    // The reader goes back to what the ring kept; from there the page that
    // comes is contiguous with it, until the next drop.
    QMetaObject::invokeMethod(Reader_, &LogReader::LoadOlder,
                              Qt::QueuedConnection, Filter_, room,
                              ResumeCursors());
    Dropped_ = {};
}

// For each source that lost lines at the old end: the oldest line of it that
// is still in the ring, or the end of its file if none is.
LogResume LogModel::ResumeCursors() const {
    LogResume resume;
    for (int i = 0; i < SOURCE_COUNT; ++i) {
        if (!Dropped_[static_cast<size_t>(i)]) {
            continue;
        }
        LogResume::Cursor& cursor = resume.Sources[static_cast<size_t>(i)];
        cursor.What = LogResume::Kind::End;
        for (const LogLine& line : Lines_) {
            if (static_cast<int>(line.Origin) == i) {
                cursor.What = LogResume::Kind::Line;
                cursor.File = line.File;
                cursor.Offset = line.Offset;
                cursor.OrderMs = line.OrderMs;
                break;
            }
        }
    }
    return resume;
}

void LogModel::Note(const LogLine& line) {
    if (!line.Category.isEmpty()) {
        ++Categories_[line.Category];
    }
}

void LogModel::Forget(const LogLine& line) {
    if (line.Category.isEmpty()) {
        return;
    }
    const auto it = Categories_.find(line.Category);
    if (it != Categories_.end() && --it.value() <= 0) {
        Categories_.erase(it);
    }
}

void LogModel::DropFromFront(const LogLine& line) {
    Dropped_[static_cast<size_t>(line.Origin)] = true;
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
        DropFromFront(Lines_[i]);
    }
    Lines_.erase(Lines_.begin(),
                 Lines_.begin() + static_cast<std::ptrdiff_t>(count));
    FirstSeq_ = limit;
}

void LogModel::Append(std::vector<LogLine>&& lines) {
    const size_t capacity = static_cast<size_t>(ReaderOptions_.MaxLines);
    if (lines.size() > capacity) {
        lines.erase(lines.begin(),
                    lines.end() - static_cast<std::ptrdiff_t>(capacity));
    }
    if (lines.empty()) {
        return;
    }
    if (Lines_.size() + lines.size() > capacity) {
        DropOldest(Lines_.size() + lines.size() - capacity);
    }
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

void LogModel::Prepend(std::vector<LogLine>&& lines) {
    const size_t capacity = static_cast<size_t>(ReaderOptions_.MaxLines);
    const size_t room = capacity > Lines_.size() ? capacity - Lines_.size() : 0;
    if (lines.size() > room) {
        // The newest of the page touch the lines we have; the rest has no room.
        for (size_t i = 0; i + room < lines.size(); ++i) {
            DropFromFront(lines[i]);
        }
        lines.erase(lines.begin(),
                    lines.end() - static_cast<std::ptrdiff_t>(room));
    }
    if (lines.empty()) {
        return;
    }
    FirstSeq_ -= static_cast<std::int64_t>(lines.size());
    std::vector<std::int64_t> added;
    for (size_t i = 0; i < lines.size(); ++i) {
        Note(lines[i]);
        if (Filter_.Matches(lines[i])) {
            added.push_back(FirstSeq_ + static_cast<std::int64_t>(i));
        }
    }
    Lines_.insert(Lines_.begin(), std::make_move_iterator(lines.begin()),
                  std::make_move_iterator(lines.end()));
    if (!added.empty()) {
        beginInsertRows({}, 0, static_cast<int>(added.size()) - 1);
        Visible_.insert(Visible_.begin(), added.begin(), added.end());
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
    // The reader has no older lines of a file that was read again.
    Dropped_[static_cast<size_t>(source)] = false;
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
    const bool couldLoad = canLoadOlder();
    const QStringList categoriesBefore = CategoryList_;
    LogBatch copy = batch;
    switch (batch.Kind) {
        case LogBatch::Type::Initial: {
            beginResetModel();
            Lines_.clear();
            Visible_.clear();
            Categories_.clear();
            Dropped_ = {};
            FirstSeq_ = 0;
            std::vector<LogLine> lines = std::move(copy.Lines);
            const size_t capacity =
                static_cast<size_t>(ReaderOptions_.MaxLines);
            if (lines.size() > capacity) {
                lines.erase(
                    lines.begin(),
                    lines.end() - static_cast<std::ptrdiff_t>(capacity));
            }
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
        case LogBatch::Type::Older:
            Prepend(std::move(copy.Lines));
            break;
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

    bool changedFlags = false;
    if (batch.Kind != LogBatch::Type::Live) {
        changedFlags = OlderLeft_ != batch.OlderLeft;
        OlderLeft_ = batch.OlderLeft;
        if (BudgetHit_ != batch.BudgetHit) {
            BudgetHit_ = batch.BudgetHit;
            emit budgetHitChanged();
        }
        if (batch.Kind == LogBatch::Type::Older && LoadingOlder_) {
            LoadingOlder_ = false;
            emit loadingOlderChanged();
        }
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
    if (couldLoad != canLoadOlder() || changedFlags) {
        emit canLoadOlderChanged();
    }
    // The next batch may go out.
    QMetaObject::invokeMethod(Reader_, &LogReader::Acknowledge,
                              Qt::QueuedConnection);
    emit batchApplied();
}

}  // namespace roost::logs
