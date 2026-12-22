#include "sessions/qml_types/sessions_list.hpp"

#include <QDir>
#include <QFileInfo>
#include <QFuture>
#include <QPromise>

#include <algorithm>
#include <memory>
#include <utility>

#include "sessions/model/agent_icon.hpp"
#include "sessions/model/directory.hpp"
#include "sessions/model/row_diff.hpp"

namespace roost::sessions {

namespace {

enum class ERole : int {
    Kind = Qt::UserRole,
    Key,
    Agent,
    Id,
    Title,
    AgentTitle,
    State,
    Cwd,
    StartedAt,
    Category,
    ColorIndex,
    Unread,
    IsOpen,
    Archived,
    Count,
    UnreadCount,
    Folded,
    Pinned,
    StartsUnpinned,
    WaitingSince,
};

constexpr int role(ERole value) { return static_cast<int>(value); }

const QString HEADER_PREFIX = QStringLiteral("header:");

QString keyOf(const QVariant& ref) {
    const QVariantMap map = ref.toMap();
    const QString agent = map.value(QStringLiteral("agent")).toString();
    const QString id = map.value(QStringLiteral("id")).toString();
    return agent.isEmpty() || id.isEmpty() ? QString() : SessionKey(agent, id);
}

QVariant nullVariant() { return QVariant::fromValue(nullptr); }

QString tabName(ETab tab) {
    switch (tab) {
        case ETab::Active:
            return QStringLiteral("active");
        case ETab::Unread:
            return QStringLiteral("unread");
        case ETab::All:
            break;
    }
    return QStringLiteral("all");
}

QString sortName(ESort sort) {
    switch (sort) {
        case ESort::Waiting:
            return QStringLiteral("waiting");
        case ESort::Recent:
            return QStringLiteral("recent");
        case ESort::Category:
            break;
    }
    return QStringLiteral("category");
}

const QStringList SORT_NAMES = {sortName(ESort::Category),
                                sortName(ESort::Waiting),
                                sortName(ESort::Recent)};

bool isStopRow(const Row& row) {
    return row.Kind == ERowKind::Session || row.Folded;
}

}  // namespace

struct SessionsList::Exposed {
    bool Ready = false;
    bool Saving = false;
    bool ReadOnly = false;
    QString Problem;
    QString Opened;
    QString Query;
    QString Tab;
    QString Sort;
    bool Archive = false;
    bool Compact = false;
    QString NewAgent;
    QMap<QString, QString> NewModes;
    QStringList Favorites;
    TabCounts Counts;
    QStringList Known;
    QString CursorKey;
    int CursorRow = -1;
    std::optional<QString> CursorCategory;
};

SessionsList::SessionsList(QObject* parent)
    : QAbstractListModel(parent), Pool_(std::make_unique<QThreadPool>()) {
    Pool_->setMaxThreadCount(2);
}

SessionsList::~SessionsList() {
    // ~QThreadPool waits for its tasks, and a read of a hung mount never
    // returns: the window would not close. A busy pool is leaked on purpose
    // (the tasks only hold shared state, and the process is ending or the
    // thread is stuck anyway); an idle one is deleted as usual.
    if (Pool_->activeThreadCount() > 0) {
        Pool_.release();
    }
}

QStringList SessionsList::sourceRoleNames() {
    return {QStringLiteral("agent"),      QStringLiteral("id"),
            QStringLiteral("title"),      QStringLiteral("cwd"),
            QStringLiteral("state"),      QStringLiteral("startedAt"),
            QStringLiteral("agentTitle"), QStringLiteral("waitingSince"),
            QStringLiteral("activeAt")};
}

int SessionsList::rowCount(const QModelIndex& parent) const {
    return parent.isValid() ? 0 : static_cast<int>(Rows_.size());
}

QVariant SessionsList::data(const QModelIndex& index, int roleId) const {
    if (!index.isValid() || index.row() < 0 ||
        index.row() >= static_cast<int>(Rows_.size())) {
        return {};
    }
    const Row& row = Rows_[index.row()];
    const bool session = row.Kind == ERowKind::Session;
    switch (static_cast<ERole>(roleId)) {
        case ERole::Kind:
            return session ? QStringLiteral("session")
                           : QStringLiteral("header");
        case ERole::Key:
            return row.Key;
        case ERole::Category:
            return row.Category;
        case ERole::ColorIndex:
            return State_.ColorIndex(row.Category);
        case ERole::Agent:
            return session ? QVariant(row.Agent) : QVariant();
        case ERole::Id:
            return session ? QVariant(row.Id) : QVariant();
        case ERole::Title:
            return session ? QVariant(row.Title) : QVariant();
        case ERole::AgentTitle:
            return session ? QVariant(row.AgentTitle) : QVariant();
        case ERole::State:
            return session ? QVariant(row.State) : QVariant();
        case ERole::Cwd:
            return session ? QVariant(row.Cwd) : QVariant();
        case ERole::StartedAt:
            return session && row.StartedAt != 0 ? QVariant(row.StartedAt)
                                                 : QVariant();
        case ERole::WaitingSince:
            return session && row.WaitingSince != 0 ? QVariant(row.WaitingSince)
                                                    : QVariant();
        case ERole::Unread:
            return session ? QVariant(row.Unread) : QVariant();
        case ERole::IsOpen:
            return session ? QVariant(row.IsOpen) : QVariant();
        case ERole::Archived:
            return session ? QVariant(row.Archived) : QVariant();
        case ERole::Count:
            return session ? QVariant() : QVariant(row.Count);
        case ERole::UnreadCount:
            return session ? QVariant() : QVariant(row.UnreadCount);
        case ERole::Folded:
            return session ? QVariant() : QVariant(row.Folded);
        case ERole::Pinned:
            return session ? QVariant() : QVariant(row.Pinned);
        case ERole::StartsUnpinned:
            return session ? QVariant() : QVariant(row.StartsUnpinned);
    }
    return {};
}

QHash<int, QByteArray> SessionsList::roleNames() const {
    return {{role(ERole::Kind), "kind"},
            {role(ERole::Key), "key"},
            {role(ERole::Agent), "agent"},
            {role(ERole::Id), "id"},
            {role(ERole::Title), "title"},
            {role(ERole::AgentTitle), "agentTitle"},
            {role(ERole::State), "state"},
            {role(ERole::Cwd), "cwd"},
            {role(ERole::StartedAt), "startedAt"},
            {role(ERole::Category), "category"},
            {role(ERole::ColorIndex), "colorIndex"},
            {role(ERole::Unread), "unread"},
            {role(ERole::IsOpen), "isOpen"},
            {role(ERole::Archived), "archived"},
            {role(ERole::Count), "count"},
            {role(ERole::UnreadCount), "unreadCount"},
            {role(ERole::Folded), "folded"},
            {role(ERole::Pinned), "pinned"},
            {role(ERole::StartsUnpinned), "startsUnpinned"},
            {role(ERole::WaitingSince), "waitingSince"}};
}

// Properties.

QString SessionsList::instanceId() const { return State_.Instance(); }

void SessionsList::setInstanceId(const QString& instanceId) {
    // The view of the state read is that of the instance it was read for.
    if (Ready_ || instanceId == State_.Instance()) {
        return;
    }
    State_.SetInstance(instanceId);
    emit instanceIdChanged();
}

QAbstractItemModel* SessionsList::source() const { return Source_; }

void SessionsList::setSource(QAbstractItemModel* source) {
    if (source == Source_) {
        return;
    }
    if (Source_ != nullptr) {
        disconnect(Source_, nullptr, this, nullptr);
    }
    Source_ = source;
    if (source != nullptr) {
        connect(source, &QAbstractItemModel::modelReset, this, [this] {
            ResetPending_ = true;
            scheduleSync();
        });
        connect(source, &QAbstractItemModel::destroyed, this, [this] {
            ResetPending_ = true;
            setSourceLoaded(false);
            scheduleSync();
        });
        connect(source, &QAbstractItemModel::rowsInserted, this,
                [this] { scheduleSync(); });
        connect(source, &QAbstractItemModel::rowsRemoved, this,
                [this] { scheduleSync(); });
        connect(source, &QAbstractItemModel::rowsMoved, this,
                [this] { scheduleSync(); });
        connect(source, &QAbstractItemModel::dataChanged, this,
                [this] { scheduleSync(); });
        connect(source, &QAbstractItemModel::layoutChanged, this,
                [this] { scheduleSync(); });
    }
    ResetPending_ = true;
    scheduleSync();
    emit sourceChanged();
}

bool SessionsList::sourceLoaded() const { return SourceLoaded_; }

void SessionsList::setSourceLoaded(bool loaded) {
    if (loaded == SourceLoaded_) {
        return;
    }
    SourceLoaded_ = loaded;
    scheduleSync();
    emit sourceLoadedChanged();
}

QVariant SessionsList::opened() const {
    const QString key = State_.View().Opened;
    const qsizetype slash = key.indexOf(QLatin1Char('/'));
    if (slash < 0) {
        return nullVariant();
    }
    return QVariantMap{{QStringLiteral("agent"), key.left(slash)},
                       {QStringLiteral("id"), key.mid(slash + 1)}};
}

void SessionsList::setOpened(const QVariant& ref) {
    if (!Ready_) {
        EarlyOpened_ = ref;
        return;
    }
    const QString key = keyOf(ref);
    edit([&] { return State_.SetOpened(key); });
}

bool SessionsList::ready() const { return Ready_; }

bool SessionsList::saving() const {
    return InFlight_ || !Dirty_.isEmpty() || SyncQueued_;
}

bool SessionsList::readOnly() const { return ReadFailed_ || State_.ReadOnly(); }

QString SessionsList::problem() const {
    if (!State_.Problem().isEmpty()) {
        return State_.Problem();
    }
    return !ReadProblem_.isEmpty() ? ReadProblem_ : SaveProblem_;
}

QUrl SessionsList::agentIcon(const QString& agent) {
    auto found = AgentIcons_.constFind(agent);
    if (found == AgentIcons_.constEnd()) {
        found = AgentIcons_.insert(agent, ResolveAgentIcon(agent));
    }
    return *found;
}

QUrl SessionsList::bundledAgentIcon(const QString& agent) const {
    return ResolveBundledAgentIcon(agent);
}

QVariantMap SessionsList::checkDirectory(const QString& typed) const {
    const DirectoryCheck check = CheckDirectory(typed);
    return {{QStringLiteral("path"), check.Path},
            {QStringLiteral("problem"), check.Problem}};
}

QString SessionsList::shownDirectory(const QString& path) const {
    return ShownDirectory(path);
}

QString SessionsList::query() const { return State_.View().Query; }

void SessionsList::setQuery(const QString& query) {
    edit([&] { return State_.SetQuery(query); });
}

QString SessionsList::tab() const { return tabName(State_.View().Tab); }

void SessionsList::setTab(const QString& tab) {
    static const QStringList NAMES = {tabName(ETab::All), tabName(ETab::Active),
                                      tabName(ETab::Unread)};
    const qsizetype at = NAMES.indexOf(tab);
    if (at < 0) {
        return;
    }
    edit([&] { return State_.SetTab(static_cast<ETab>(at)); });
}

QString SessionsList::sortMode() const { return sortName(State_.View().Sort); }

void SessionsList::setSortMode(const QString& sort) {
    const qsizetype at = SORT_NAMES.indexOf(sort);
    if (at < 0) {
        return;
    }
    edit([&] { return State_.SetSort(static_cast<ESort>(at)); });
}

bool SessionsList::viewArchive() const { return State_.View().ViewArchive; }

void SessionsList::setViewArchive(bool archive) {
    edit([&] { return State_.SetViewArchive(archive); });
}

bool SessionsList::compact() const { return State_.Compact(); }

void SessionsList::setCompact(bool compact) {
    edit([&] { return State_.SetCompact(compact); });
}

QString SessionsList::newAgent() const { return State_.NewAgent(); }

void SessionsList::setNewAgent(const QString& agent) {
    edit([&] { return State_.SetNewAgent(agent); });
}

QVariantMap SessionsList::newModes() const {
    QVariantMap modes;
    const auto& stored = State_.NewModes();
    for (auto it = stored.begin(); it != stored.end(); ++it) {
        modes.insert(it.key(), it.value());
    }
    return modes;
}

void SessionsList::setNewMode(const QString& agent, const QString& mode) {
    edit([&] { return State_.SetNewMode(agent, mode); });
}

QStringList SessionsList::favorites() const { return State_.Favorites(); }

QString SessionsList::toggleFavorite(const QString& typed) {
    const DirectoryCheck check = CheckDirectory(typed);
    const QString path = QDir::cleanPath(check.Path);
    if (check.Problem.isEmpty() || State_.Favorites().contains(path)) {
        edit([&] { return State_.ToggleFavorite(path); });
        return {};
    }
    return check.Problem;
}

void SessionsList::completeDirectory(const QString& typed) {
    if (PendingCompletions_.contains(typed)) {
        return;
    }
    PendingCompletions_.insert(typed);
    auto promise = std::make_shared<QPromise<DirectoryCompletion>>();
    QFuture<DirectoryCompletion> future = promise->future();
    promise->start();
    Pool_->start([promise, typed] {
        promise->addResult(CompleteDirectory(typed));
        promise->finish();
    });
    future.then(this, [this, typed](const DirectoryCompletion& done) {
        PendingCompletions_.remove(typed);
        emit directoryCompleted(
            typed, {{QStringLiteral("text"), done.Text},
                    {QStringLiteral("candidates"), done.Candidates},
                    {QStringLiteral("truncated"), done.Truncated}});
    });
}

void SessionsList::probeDirectories(const QStringList& paths) {
    // One task per path: a hung mount hides only its own answer.
    for (const QString& path : paths) {
        if (PendingProbes_.contains(path)) {
            continue;
        }
        PendingProbes_.insert(path);
        auto promise = std::make_shared<QPromise<bool>>();
        QFuture<bool> future = promise->future();
        promise->start();
        Pool_->start([promise, path] {
            promise->addResult(QFileInfo(path).isDir());
            promise->finish();
        });
        future.then(this, [this, path](bool exists) {
            PendingProbes_.remove(path);
            emit directoriesProbed({{path, exists}});
        });
    }
}

QVariantMap SessionsList::counts() const {
    return {{QStringLiteral("all"), Counts_.All},
            {QStringLiteral("active"), Counts_.Active},
            {QStringLiteral("unread"), Counts_.Unread}};
}

QStringList SessionsList::knownCategories() const { return Known_; }

int SessionsList::cursorRow() const { return indexOfRow(CursorKey_); }

QVariant SessionsList::cursorSession() const {
    const int row = cursorRow();
    if (row < 0 || Rows_[row].Kind != ERowKind::Session) {
        return nullVariant();
    }
    return QVariantMap{{QStringLiteral("agent"), Rows_[row].Agent},
                       {QStringLiteral("id"), Rows_[row].Id}};
}

std::optional<QString> SessionsList::cursorCategoryOf() const {
    const int row = cursorRow();
    if (row < 0 || !isStopRow(Rows_[row])) {
        return std::nullopt;
    }
    return Rows_[row].Category;
}

QVariant SessionsList::cursorCategory() const {
    const std::optional<QString> category = cursorCategoryOf();
    return category ? QVariant(*category) : nullVariant();
}

// The cursor.

// The marker is taken by the next sync, not here: the rows that came before it
// are read by that sync, and they may not have been read yet.
void SessionsList::sourceListed(const QString& agent) {
    if (agent.isEmpty()) {
        return;
    }
    // Nothing to end: the default is over, and no sync is on its way that
    // could be the one to put the cursor there.
    if (!CursorOnFirstByDefault_ && !SyncQueued_) {
        return;
    }
    PendingListed_.insert(agent);
    scheduleSync();
}

void SessionsList::move(int step) {
    const std::vector<QString> all = stops();
    if (all.empty()) {
        return;
    }
    const auto at = std::ranges::find(all, CursorKey_);
    int target = 0;
    if (at != all.end()) {
        target = std::clamp(static_cast<int>(at - all.begin()) + step, 0,
                            static_cast<int>(all.size()) - 1);
    }
    setCursor(all[target]);
}

bool SessionsList::setCursorRow(int row) {
    if (row < 0 || row >= static_cast<int>(Rows_.size()) ||
        !isStopRow(Rows_[row])) {
        return false;
    }
    setCursor(Rows_[row].Key);
    return true;
}

int SessionsList::rowOf(const QVariant& ref) const {
    const QString key = keyOf(ref);
    return key.isEmpty() ? -1 : indexOfRow(key);
}

QVariant SessionsList::refAt(int row) const {
    if (row < 0 || row >= static_cast<int>(Rows_.size()) ||
        Rows_[row].Kind != ERowKind::Session) {
        return nullVariant();
    }
    return QVariantMap{{QStringLiteral("agent"), Rows_[row].Agent},
                       {QStringLiteral("id"), Rows_[row].Id}};
}

QString SessionsList::waitingText(qint64 since, qint64 now) const {
    return WaitingText(since, now);
}

QString SessionsList::shortPath(const QString& path) const {
    const QString canonical = QFileInfo(QDir::homePath()).canonicalFilePath();
    return ShortPath(path, canonical.isEmpty() ? QDir::homePath() : canonical);
}

QVariant SessionsList::sessionOf(const QVariant& ref) const {
    const QString key = keyOf(ref);
    if (key.isEmpty()) {
        return nullVariant();
    }
    for (const SessionEntry& entry : State_.Entries()) {
        if (SessionKey(entry.Agent, entry.Id) == key) {
            return QVariantMap{
                {QStringLiteral("category"), entry.Category},
                {QStringLiteral("title"),
                 entry.Name.isEmpty() ? entry.AgentTitle : entry.Name},
                {QStringLiteral("archived"), entry.Archived}};
        }
    }
    return nullVariant();
}

QVariant SessionsList::oldestWaiting(const QVariant& opened) const {
    const std::vector<SessionEntry> entries = State_.Entries();
    const SessionEntry* oldest = OldestWaiting(entries, keyOf(opened));
    return oldest == nullptr
               ? nullVariant()
               : QVariantMap{{QStringLiteral("agent"), oldest->Agent},
                             {QStringLiteral("id"), oldest->Id}};
}

QVariantList SessionsList::search(const QString& text) const {
    QVariantList found;
    if (!Ready_ || holding()) {
        return found;
    }
    const QStringList words = QueryWords(text);
    const bool archive = State_.View().ViewArchive;
    for (const SessionEntry& entry : State_.Entries()) {
        if (entry.Archived != archive || !Matches(entry, words)) {
            continue;
        }
        found.append(QVariantMap{{QStringLiteral("agent"), entry.Agent},
                                 {QStringLiteral("id"), entry.Id},
                                 {QStringLiteral("title"), TitleOf(entry)},
                                 {QStringLiteral("cwd"), entry.Cwd},
                                 {QStringLiteral("state"), entry.State},
                                 {QStringLiteral("category"), entry.Category}});
    }
    return found;
}

// Edits.

void SessionsList::toggleFold(const QString& category) {
    edit([&] { return State_.ToggleFold(category); });
}

void SessionsList::setFolded(const QString& category, bool folded) {
    if (State_.View().Folded.contains(category) != folded) {
        toggleFold(category);
    }
}

void SessionsList::unfoldAll() {
    edit([&] { return State_.UnfoldAll(); });
}

void SessionsList::togglePin(const QString& category) {
    edit([&] { return State_.TogglePin(category); });
}

void SessionsList::nextTab() {
    const ETab now = State_.View().Tab;
    const ETab next = now == ETab::All      ? ETab::Active
                      : now == ETab::Active ? ETab::Unread
                                            : ETab::All;
    edit([&] { return State_.SetTab(next); });
}

void SessionsList::nextSort() {
    const auto now = static_cast<int>(State_.View().Sort);
    const int next = (now + 1) % static_cast<int>(SORT_NAMES.size());
    edit([&] { return State_.SetSort(static_cast<ESort>(next)); });
}

void SessionsList::setCategory(const QVariant& ref, const QString& name) {
    const QString key = keyOf(ref);
    edit([&] { return State_.SetCategory(key, name); });
}

void SessionsList::rename(const QVariant& ref, const QString& name) {
    const QString key = keyOf(ref);
    edit([&] { return State_.Rename(key, name); });
}

void SessionsList::setArchived(const QVariant& ref, bool archived) {
    const QString key = keyOf(ref);
    edit([&] { return State_.SetArchived(key, archived); });
}

void SessionsList::forget(const QVariant& ref) {
    const QString key = keyOf(ref);
    edit([&] { return State_.Forget(key); });
}

bool SessionsList::reveal(const QVariant& ref) {
    const QString key = keyOf(ref);
    const std::optional<QString> category = listedCategory(key);
    if (!Ready_ || !category) {
        return false;
    }
    bool archived = false;
    for (const SessionEntry& entry : State_.Entries()) {
        if (SessionKey(entry.Agent, entry.Id) == key) {
            archived = entry.Archived;
        }
    }
    edit([&] {
        bool changed = State_.SetQuery(QString());
        changed |= State_.SetTab(ETab::All);
        changed |= State_.SetViewArchive(archived);
        // A flat order shows every session, and its folds stay in the document.
        if (State_.View().Sort == ESort::Category &&
            State_.View().Folded.contains(*category)) {
            changed |= State_.ToggleFold(*category);
        }
        return changed;
    });
    const bool shown = indexOfRow(key) >= 0;
    if (shown) {
        setCursor(key);
    }
    return shown;
}

// The store.

void SessionsList::restore(const QVariantMap& document) {
    const QJsonObject doc = QJsonObject::fromVariantMap(document);
    if (Ready_ && !ReadFailed_ && Echo_ && *Echo_ == doc) {
        Echo_.reset();
        Reading_ = false;
        Stored_ = doc;
        refreshDirty();
        return;
    }
    changing([&] {
        // A foreign document is taken in, except the keys where our state
        // differs from the last document of the store: unsent edits and those
        // of a write in flight. They stay ours, and go out as a patch. A write
        // of ours still in flight is later in the store than this document;
        // its echo is a foreign document too, and brings nothing new.
        QJsonObject merged = doc;
        if (Ready_ && !ReadFailed_) {
            if (const std::optional<QJsonObject> ours = currentDocument()) {
                for (const KeyPath& path : PatchPaths(DiffOf(Stored_, *ours))) {
                    // Whoever wrote the document says what version it is.
                    if (path == KeyPath{QStringLiteral("version")}) {
                        continue;
                    }
                    // A leaf of the view of an instance that the document
                    // lacks: the whole view is ours, as the instance shows it,
                    // else a lone leaf would pass for the view of the instance
                    // and hide the shared one it was seeded from.
                    const KeyPath own{QStringLiteral("view"),
                                      State_.Instance()};
                    if (!State_.Instance().isEmpty() &&
                        path.size() > own.size() &&
                        path.first(own.size()) == own &&
                        !ValueAt(merged, own).isObject()) {
                        SetAt(merged, own, ValueAt(*ours, own));
                        continue;
                    }
                    SetAt(merged, path, ValueAt(*ours, path));
                }
            }
        }
        Echo_.reset();
        Reading_ = false;
        State_.Restore(merged);
        Stored_ = doc;
        ReadFailed_ = false;
        ReadProblem_.clear();
        Ready_ = true;
        if (EarlyOpened_) {
            State_.SetOpened(keyOf(*EarlyOpened_));
            EarlyOpened_.reset();
        }
        syncBody();
        requestSave();
    });
}

void SessionsList::readFailed(const QString& error) {
    changing([&] {
        ReadFailed_ = true;
        Reading_ = false;
        ReadProblem_ =
            error.isEmpty() ? QStringLiteral("the store read failed") : error;
        Ready_ = true;
        if (EarlyOpened_) {
            State_.SetOpened(keyOf(*EarlyOpened_));
            EarlyOpened_.reset();
        }
        syncBody();
    });
}

void SessionsList::saveFinished(const QString& error) {
    if (!InFlight_) {
        return;
    }
    changing([&] {
        InFlight_ = false;
        // The echo comes before the answer; one that did not come (or was a
        // document of another writer) leaves the store as our write made it.
        if (error.isEmpty() && Echo_) {
            Stored_ = *Echo_;
        }
        Echo_.reset();
        // After a failed write the paths are still ours to write: nothing will
        // come back from it, and the next edit or change of the source
        // writes them again.
        refreshDirty();
        if (!error.isEmpty()) {
            SaveProblem_ = error;
            return;
        }
        SaveProblem_.clear();
        if (!Dirty_.isEmpty() && !Reading_) {
            sendSave();
        }
    });
}

void SessionsList::storeLost() {
    // The write in flight ends with its own answer, an error.
    Reading_ = true;
}

std::optional<QJsonObject> SessionsList::currentDocument() const {
    return State_.ToDocument(Stored_);
}

void SessionsList::refreshDirty() {
    Dirty_.clear();
    if (!Ready_ || readOnly()) {
        return;
    }
    if (const std::optional<QJsonObject> ours = currentDocument()) {
        Dirty_ = PatchPaths(DiffOf(Stored_, *ours));
    }
}

void SessionsList::requestSave() {
    if (!Ready_) {
        return;
    }
    refreshDirty();
    if (!Dirty_.isEmpty() && !InFlight_ && !Reading_) {
        sendSave();
    }
}

void SessionsList::retrySave() {
    if (!Dirty_.isEmpty() && !InFlight_ && !Reading_ && Ready_ && !readOnly()) {
        sendSave();
    }
}

void SessionsList::sendSave() {
    const std::optional<QJsonObject> document = currentDocument();
    if (!document || readOnly()) {
        Dirty_.clear();
        return;
    }
    const QJsonObject patch = DiffOf(Stored_, *document);
    if (patch.isEmpty()) {
        Dirty_.clear();
        return;
    }
    InFlight_ = true;
    Echo_ = *document;
    emit saveRequested(patch.toVariantMap());
}

// Rows.

void SessionsList::scheduleSync() {
    if (SyncQueued_) {
        return;
    }
    changing([this] { SyncQueued_ = true; });
    QMetaObject::invokeMethod(this, [this] { sync(); }, Qt::QueuedConnection);
}

void SessionsList::sync() {
    changing([this] {
        SyncQueued_ = false;
        if (Ready_) {
            syncBody();
            retrySave();
        }
    });
}

bool SessionsList::holding() const { return ResetPending_ && !SourceLoaded_; }

// Takes the source if it is loaded and publishes the rows. A reset source that
// is not loaded again keeps the state as it is and shows nothing: the cursor
// waits for the list.
void SessionsList::syncBody() {
    if (!Ready_) {
        return;
    }
    const bool hold = holding();
    if (SourceLoaded_ && State_.Update(readSource())) {
        requestSave();
    }
    const bool reset = ResetPending_ && SourceLoaded_;
    if (reset) {
        ResetPending_ = false;
    }
    publish(reset || (hold && !Rows_.empty()), hold);
    // The listings that ended are those of the rows just read. The cursor is
    // no longer held on the first stop once each agent of the sessions the
    // list shows has ended its listing since the cursor was put there: a
    // session that comes later is a new one. The sessions that are not shown
    // (archived, filtered out) do not count: their agent may never say it.
    const QSet<QString> listed = std::exchange(PendingListed_, {});
    if (CursorOnFirstByDefault_ && !hold) {
        ListedAgents_.unite(listed);
        CursorOnFirstByDefault_ =
            std::ranges::any_of(Rows_, [&](const Row& row) {
                return row.Kind == ERowKind::Session &&
                       !ListedAgents_.contains(row.Agent);
            });
    }
}

void SessionsList::edit(const std::function<bool()>& apply) {
    if (!Ready_) {
        return;
    }
    changing([&] {
        CursorOnFirstByDefault_ = false;
        const bool changed = apply();
        publish(false, holding());
        if (changed) {
            requestSave();
        }
    });
}

void SessionsList::publish(bool asReset, bool hold) {
    RowsResult result;
    if (!hold) {
        result = BuildRows(State_.Entries(), State_.View());
    }
    const std::vector<QString> oldStops = stops();
    if (asReset) {
        beginResetModel();
        Rows_ = std::move(result.Rows);
        endResetModel();
    } else {
        applySteps(result.Rows);
    }
    Counts_ = result.Counts;

    QSet<QString> known;
    if (!hold) {
        for (const SessionEntry& entry : State_.Entries()) {
            if (!entry.Category.isEmpty()) {
                known.insert(entry.Category);
            }
        }
    }
    Known_ = QStringList(known.begin(), known.end());
    Known_.sort();

    QHash<QString, int> colors;
    bool colorsMoved = false;
    for (const Row& row : Rows_) {
        const int index = State_.ColorIndex(row.Category);
        colors.insert(row.Category, index);
        const auto shown = ShownColors_.constFind(row.Category);
        colorsMoved |= shown != ShownColors_.cend() && *shown != index;
    }
    ShownColors_ = std::move(colors);
    if (colorsMoved && !asReset) {
        emit dataChanged(index(0), index(static_cast<int>(Rows_.size()) - 1),
                         {role(ERole::ColorIndex)});
    }

    if (!hold) {
        reconcileCursor(oldStops, asReset);
    }
    emit entriesChanged();
}

void SessionsList::applySteps(const std::vector<Row>& rows) {
    for (const RowStep& step : DiffRows(Rows_, rows)) {
        switch (step.Kind) {
            case ERowStep::Remove:
                beginRemoveRows({}, step.From, step.From);
                Rows_.erase(Rows_.begin() + step.From);
                endRemoveRows();
                break;
            case ERowStep::Move:
                beginMoveRows({}, step.From, step.From, {}, step.To);
                std::rotate(Rows_.begin() + step.To, Rows_.begin() + step.From,
                            Rows_.begin() + step.From + 1);
                endMoveRows();
                break;
            case ERowStep::Insert:
                beginInsertRows({}, step.To, step.To);
                Rows_.insert(Rows_.begin() + step.To, rows[step.To]);
                endInsertRows();
                break;
            case ERowStep::Change:
                Rows_[step.To] = rows[step.To];
                emit dataChanged(index(step.To), index(step.To));
                break;
        }
    }
}

std::vector<QString> SessionsList::stops() const {
    std::vector<QString> out;
    for (const Row& row : Rows_) {
        if (isStopRow(row)) {
            out.push_back(row.Key);
        }
    }
    return out;
}

int SessionsList::indexOfRow(const QString& key) const {
    if (key.isEmpty()) {
        return -1;
    }
    for (int i = 0; i < static_cast<int>(Rows_.size()); ++i) {
        if (Rows_[i].Key == key) {
            return i;
        }
    }
    return -1;
}

std::optional<QString> SessionsList::listedCategory(const QString& key) const {
    for (const SessionEntry& entry : State_.Entries()) {
        if (SessionKey(entry.Agent, entry.Id) == key) {
            return entry.Category;
        }
    }
    return std::nullopt;
}

bool SessionsList::categoryListed(const QString& category) const {
    const std::vector<SessionEntry> entries = State_.Entries();
    return std::ranges::any_of(entries, [&](const SessionEntry& entry) {
        return entry.Category == category;
    });
}

void SessionsList::setCursor(const QString& key) {
    if (key == CursorKey_) {
        return;
    }
    changing([&] {
        CursorKey_ = key;
        CursorOnFirstByDefault_ = false;
    });
}

// The cursor after the rows changed. A kept stop stays. Otherwise: in a reset,
// the opened session, else the first stop; a header that was unfolded, its
// first session; a session folded away, its folded header; a session or
// header that is gone from the list, the stop that took its place (the
// previous if it was the last); anything else, the first stop. Rows that come
// into an empty list put the cursor on the first stop, and while the user has
// not touched the list and the listing that brought them has not ended
// (sourceListed) it stays on the first stop, whatever rows come above.
void SessionsList::reconcileCursor(const std::vector<QString>& oldStops,
                                   bool reset) {
    const std::vector<QString> now = stops();
    const auto isStop = [&](const QString& key) {
        return std::ranges::find(now, key) != now.end();
    };
    if (now.empty()) {
        CursorKey_.clear();
        CursorOnFirstByDefault_ = false;
        return;
    }
    const QString first = now.front();
    // A reset comes from the source, not from the user: while the default is
    // held, rows of the parts that follow still go above the cursor.
    const bool held = CursorOnFirstByDefault_;
    if (!CursorKey_.isEmpty() && isStop(CursorKey_)) {
        if (held) {
            CursorKey_ = first;
        }
        return;
    }
    if (reset && held) {
        CursorKey_ = first;
        return;
    }
    CursorOnFirstByDefault_ = false;
    if (reset) {
        const QString opened = State_.View().Opened;
        CursorKey_ = isStop(opened) ? opened : first;
        return;
    }
    if (CursorKey_.isEmpty()) {
        CursorKey_ = first;
        CursorOnFirstByDefault_ = true;
        ListedAgents_.clear();
        return;
    }
    const auto samePlace = [&] {
        const auto old = std::ranges::find(oldStops, CursorKey_);
        if (old == oldStops.end()) {
            return first;
        }
        const auto at = static_cast<std::size_t>(old - oldStops.begin());
        return now[std::min(at, now.size() - 1)];
    };
    if (CursorKey_.startsWith(HEADER_PREFIX)) {
        const int row = indexOfRow(CursorKey_);
        if (row >= 0) {
            const bool hasSession = row + 1 < static_cast<int>(Rows_.size()) &&
                                    Rows_[row + 1].Kind == ERowKind::Session;
            CursorKey_ = hasSession ? Rows_[row + 1].Key : first;
        } else if (!categoryListed(CursorKey_.mid(HEADER_PREFIX.size()))) {
            CursorKey_ = samePlace();
        } else {
            CursorKey_ = first;
        }
        return;
    }
    const std::optional<QString> category = listedCategory(CursorKey_);
    if (!category) {
        CursorKey_ = samePlace();
    } else if (isStop(HEADER_PREFIX + *category)) {
        CursorKey_ = HEADER_PREFIX + *category;
    } else {
        CursorKey_ = first;
    }
}

std::vector<SessionEntry> SessionsList::readSource() const {
    std::vector<SessionEntry> out;
    if (Source_ == nullptr) {
        return out;
    }
    QHash<QByteArray, int> roles;
    const QHash<int, QByteArray> names = Source_->roleNames();
    for (auto it = names.cbegin(); it != names.cend(); ++it) {
        roles.insert(it.value(), it.key());
    }
    const auto read = [&](const QModelIndex& at, const char* name) {
        return Source_->data(at, roles.value(name, -1));
    };
    const int count = Source_->rowCount();
    for (int row = 0; row < count; ++row) {
        const QModelIndex at = Source_->index(row, 0);
        SessionEntry entry;
        entry.Agent = read(at, "agent").toString();
        entry.Id = read(at, "id").toString();
        if (entry.Agent.isEmpty() || entry.Id.isEmpty()) {
            continue;
        }
        entry.AgentTitle = read(at, "agentTitle").toString();
        entry.State = read(at, "state").toString();
        entry.Cwd = read(at, "cwd").toString();
        entry.StartedAt = read(at, "startedAt").toLongLong();
        entry.WaitingSince = read(at, "waitingSince").toLongLong();
        entry.ActiveAt = read(at, "activeAt").toLongLong();
        out.push_back(std::move(entry));
    }
    return out;
}

// Announcing.

SessionsList::Exposed SessionsList::snapshot() const {
    Exposed out;
    out.Ready = Ready_;
    out.Saving = saving();
    out.ReadOnly = readOnly();
    out.Problem = problem();
    out.Opened = State_.View().Opened;
    out.Query = State_.View().Query;
    out.Tab = tab();
    out.Sort = sortMode();
    out.Archive = State_.View().ViewArchive;
    out.Compact = State_.Compact();
    out.NewAgent = State_.NewAgent();
    out.NewModes = State_.NewModes();
    out.Favorites = State_.Favorites();
    out.Counts = Counts_;
    out.Known = Known_;
    out.CursorKey = CursorKey_;
    out.CursorRow = cursorRow();
    out.CursorCategory = cursorCategoryOf();
    return out;
}

void SessionsList::changing(const std::function<void()>& body) {
    const Exposed before = snapshot();
    body();
    announce(before);
}

void SessionsList::announce(const Exposed& before) {
    const Exposed now = snapshot();
    if (now.Ready != before.Ready) {
        emit readyChanged();
    }
    if (now.Saving != before.Saving) {
        emit savingChanged();
    }
    if (now.ReadOnly != before.ReadOnly) {
        emit readOnlyChanged();
    }
    if (now.Problem != before.Problem) {
        emit problemChanged();
    }
    if (now.Opened != before.Opened) {
        emit openedChanged();
    }
    if (now.Query != before.Query) {
        emit queryChanged();
    }
    if (now.Tab != before.Tab) {
        emit tabChanged();
    }
    if (now.Sort != before.Sort) {
        emit sortModeChanged();
    }
    if (now.Archive != before.Archive) {
        emit viewArchiveChanged();
    }
    if (now.Compact != before.Compact) {
        emit compactChanged();
    }
    if (now.NewAgent != before.NewAgent) {
        emit newAgentChanged();
    }
    if (now.NewModes != before.NewModes) {
        emit newModesChanged();
    }
    if (now.Favorites != before.Favorites) {
        emit favoritesChanged();
    }
    if (!(now.Counts == before.Counts)) {
        emit countsChanged();
    }
    if (now.Known != before.Known) {
        emit knownCategoriesChanged();
    }
    if (now.CursorKey != before.CursorKey ||
        now.CursorRow != before.CursorRow ||
        now.CursorCategory != before.CursorCategory) {
        emit cursorChanged();
    }
}

}  // namespace roost::sessions
