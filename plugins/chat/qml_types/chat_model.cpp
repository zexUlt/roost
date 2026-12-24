#include "chat/qml_types/chat_model.hpp"

#include <QDebug>

#include <algorithm>
#include <iterator>
#include <limits>
#include <map>

#include "chat/model/item.hpp"

namespace roost::chat {

namespace {

// The roles are the fields ParseItem gives, in this order from Qt::UserRole.
const QList<QByteArray>& roleNameList() {
    static const QList<QByteArray> NAMES = {
        "seq",   "id",       "kind",      "at",        "text",    "level",
        "name",  "toolKind", "title",     "input",     "status",  "output",
        "diffs", "parentId", "truncated", "imagePath", "entries", "parts"};
    return NAMES;
}

// A plan with no entries is no card: the backend leaves it in the slot of a
// plan that moved to the end of the feed, and an empty plan has nothing to
// show.
bool isNothing(const QVariantMap& item) {
    return item.value("kind").toString() == QStringLiteral("plan") &&
           item.value("entries").toList().isEmpty();
}

// The items of a list of the backend: valid, ascending by `seq`, one for each
// `seq` (the last wins), with no empty plan.
std::vector<QVariantMap> parseList(const QVariant& raw) {
    std::map<qlonglong, QVariantMap> bySeq;
    for (const QVariant& entry : raw.toList()) {
        if (auto item = ParseItem(entry.toMap())) {
            const qlonglong seq = item->value("seq").toLongLong();
            if (isNothing(*item)) {
                bySeq.erase(seq);
            } else {
                bySeq[seq] = std::move(*item);
            }
        }
    }
    std::vector<QVariantMap> items;
    items.reserve(bySeq.size());
    for (auto& entry : bySeq) {
        items.push_back(std::move(entry.second));
    }
    return items;
}

QString stringOf(const QVariantMap& map, const char* key) {
    return StringOf(map, key).value_or(QString());
}

}  // namespace

ChatModel::ChatModel(QObject* parent) : QAbstractListModel(parent) {}

int ChatModel::rowCount(const QModelIndex& parent) const {
    return parent.isValid() ? 0 : static_cast<int>(Items_.size());
}

QVariant ChatModel::data(const QModelIndex& index, int role) const {
    const int name = role - (Qt::UserRole + 1);
    if (!checkIndex(index, CheckIndexOption::IndexIsValid) || name < 0 ||
        name >= roleNameList().size()) {
        return {};
    }
    return Items_[static_cast<size_t>(index.row())].value(
        QString::fromLatin1(roleNameList().at(name)));
}

QHash<int, QByteArray> ChatModel::roleNames() const {
    QHash<int, QByteArray> names;
    for (int i = 0; i < roleNameList().size(); ++i) {
        names.insert(Qt::UserRole + 1 + i, roleNameList().at(i));
    }
    return names;
}

qlonglong ChatModel::seqOf(const QVariantMap& item) {
    return item.value(QStringLiteral("seq")).toLongLong();
}

void ChatModel::setMore(bool more) {
    if (More_ != more) {
        More_ = more;
        emit moreChanged();
    }
}

void ChatModel::setLoadingHistory(bool loading) {
    if (LoadingHistory_ != loading) {
        LoadingHistory_ = loading;
        emit loadingHistoryChanged();
    }
}

void ChatModel::setRev(qlonglong rev) {
    if (Rev_ != rev) {
        Rev_ = rev;
        emit revChanged();
    }
}

void ChatModel::refreshLastUser() {
    const auto last = std::find_if(
        Items_.rbegin(), Items_.rend(), [](const QVariantMap& item) {
            return stringOf(item, "kind") == QStringLiteral("user");
        });
    const int row =
        last == Items_.rend() ? -1 : static_cast<int>(Items_.rend() - last) - 1;
    const QString text = row < 0 ? QString() : stringOf(*last, "text");
    if (row != LastUserRow_ || text != LastUserText_) {
        LastUserRow_ = row;
        LastUserText_ = text;
        LastUserShown_ =
            row < 0 ? QString() : UserTextShown(last->value("parts").toList());
        emit lastUserChanged();
    }
}

void ChatModel::awaitSnapshot() {
    Pending_.clear();
    setLoadingHistory(false);
    if (Loaded_) {
        Loaded_ = false;
        emit loadedChanged();
    }
}

void ChatModel::replaceAll(const QVariantMap& payload) {
    std::vector<QVariantMap> items = parseList(payload.value("items"));
    beginResetModel();
    Items_ = std::move(items);
    endResetModel();
    refreshLastUser();
    setMore(IsTrue(payload, "more"));
    setLoadingHistory(false);
}

void ChatModel::applyItems(const QVariantList& raw) {
    for (const QVariant& entry : raw) {
        auto item = ParseItem(entry.toMap());
        if (!item) {
            continue;
        }
        const qlonglong seq = seqOf(*item);
        if (!Items_.empty() && seq < seqOf(Items_.front())) {
            continue;  // comes with a page of history
        }
        const auto at =
            std::lower_bound(Items_.begin(), Items_.end(), seq,
                             [](const QVariantMap& have, qlonglong want) {
                                 return seqOf(have) < want;
                             });
        const int row = static_cast<int>(at - Items_.begin());
        const bool found = at != Items_.end() && seqOf(*at) == seq;
        if (isNothing(*item)) {
            if (found) {
                beginRemoveRows({}, row, row);
                Items_.erase(at);
                endRemoveRows();
            }
        } else if (found) {
            *at = std::move(*item);
            emit dataChanged(index(row), index(row));
        } else {
            beginInsertRows({}, row, row);
            Items_.insert(at, std::move(*item));
            endInsertRows();
        }
    }
    refreshLastUser();
}

int ChatModel::rowOfItem(const QString& id) const {
    const auto found =
        std::ranges::find_if(Items_, [&](const QVariantMap& item) {
            return item.value(QStringLiteral("id")).toString() == id;
        });
    return found == Items_.end() ? -1
                                 : static_cast<int>(found - Items_.begin());
}

QString ChatModel::modeName() const {
    if (Mode_ == QStringLiteral("default")) {
        return {};
    }
    if (Mode_ == QStringLiteral("acceptEdits")) {
        return QStringLiteral("Accept edits");
    }
    if (Mode_ == QStringLiteral("plan")) {
        return QStringLiteral("Plan");
    }
    if (Mode_ == QStringLiteral("auto")) {
        return QStringLiteral("Auto");
    }
    if (Mode_ == QStringLiteral("bypassPermissions")) {
        return QStringLiteral("Bypass permissions");
    }
    if (Mode_ == QStringLiteral("dontAsk")) {
        return QStringLiteral("Don't ask");
    }
    return Mode_;
}

void ChatModel::applyStatus(const QVariantMap& payload) {
    const QString state = stringOf(payload, "state");
    const QString detail = stringOf(payload, "detail");
    const QString problem = stringOf(payload, "problem");
    const QString mode = stringOf(payload, "mode");
    const QVariantList work = payload.value(QStringLiteral("work")).toList();
    const QVariantList queued =
        payload.value(QStringLiteral("queued")).toList();
    const QVariantMap dialog = ParseDialog(payload.value("dialog").toMap());
    const QVariantMap statusLine =
        payload.value(QStringLiteral("statusLine")).toMap();
    const QString modelName = stringOf(payload, "modelName");
    const QString effort = stringOf(payload, "effort");
    const QVariantMap switching =
        payload.value(QStringLiteral("switching")).toMap();
    const QVariantMap categories =
        payload.value(QStringLiteral("categories")).toMap();
    const QStringList models =
        payload.value(QStringLiteral("models")).toStringList();
    const QStringList efforts =
        payload.value(QStringLiteral("efforts")).toStringList();
    const QVariantMap context =
        payload.value(QStringLiteral("context")).toMap();
    const QVariantMap limits = payload.value(QStringLiteral("limits")).toMap();
    if (State_ != state || Detail_ != detail || Problem_ != problem ||
        Mode_ != mode || Work_ != work || Queued_ != queued ||
        Dialog_ != dialog || StatusLine_ != statusLine || Effort_ != effort ||
        Context_ != context || Limits_ != limits || ModelName_ != modelName ||
        Switching_ != switching || Models_ != models || Efforts_ != efforts ||
        Categories_ != categories) {
        Categories_ = categories;
        Models_ = models;
        Efforts_ = efforts;
        Switching_ = switching;
        Dialog_ = dialog;
        State_ = state;
        Detail_ = detail;
        Problem_ = problem;
        Mode_ = mode;
        Work_ = work;
        Queued_ = queued;
        StatusLine_ = statusLine;
        ModelName_ = modelName;
        Effort_ = effort;
        Context_ = context;
        Limits_ = limits;
        emit statusChanged();
    }
}

void ChatModel::setModel(const QString& model) { emit modelRequested(model); }

void ChatModel::setEffort(const QString& effort) {
    emit effortRequested(effort);
}

void ChatModel::readContext() { emit contextRequested(); }

void ChatModel::applyRuntime(const QVariantMap& payload) {
    if (!Loaded_) {
        Pending_.append({QStringLiteral("runtime"), payload});
        return;
    }
    const QString state = stringOf(payload, "state");
    const QString problem = stringOf(payload, "problem");
    const QString version = stringOf(payload, "adapterVersion");
    const qlonglong bytes =
        WholeNumber(payload.value("downloadBytes")).value_or(0);
    const qlonglong received =
        WholeNumber(payload.value("receivedBytes")).value_or(0);
    if (RuntimeState_ != state || RuntimeProblem_ != problem ||
        AdapterVersion_ != version || DownloadBytes_ != bytes ||
        ReceivedBytes_ != received) {
        RuntimeState_ = state;
        RuntimeProblem_ = problem;
        AdapterVersion_ = version;
        DownloadBytes_ = bytes;
        ReceivedBytes_ = received;
        emit runtimeChanged();
    }
}

void ChatModel::applyEvent(const QString& kind, const QVariantMap& payload) {
    static const QStringList KINDS = {"reset", "items", "status"};
    if (!KINDS.contains(kind)) {
        return;
    }
    if (!Loaded_) {
        Pending_.append({kind, payload});
        return;
    }
    const auto rev = WholeNumber(payload.value("rev"));
    if (!rev) {
        qWarning("chat: an event %s has no rev; dropped", qPrintable(kind));
        return;
    }
    if (*rev <= Rev_) {
        return;
    }
    if (kind == QStringLiteral("reset")) {
        replaceAll(payload);
        ResetRev_ = *rev;
    } else if (kind == QStringLiteral("items")) {
        applyItems(payload.value("items").toList());
    } else {
        applyStatus(payload);
    }
    setRev(*rev);
}

void ChatModel::applySnapshot(const QVariantMap& snapshot) {
    const auto rev = WholeNumber(snapshot.value("rev"));
    if (!rev || *rev < 0) {
        qWarning("chat: a snapshot has no rev; ignored");
        return;
    }
    replaceAll(snapshot);
    ResetRev_ = *rev;
    setRev(*rev);
    // Runtime and status of the snapshot first: what was kept comes after.
    const QVariantMap runtime = snapshot.value("runtime").toMap();
    const bool wasLoaded = Loaded_;
    Loaded_ = true;
    if (!runtime.isEmpty()) {
        applyRuntime(runtime);
    }
    if (snapshot.value("status").typeId() == QMetaType::QVariantMap) {
        applyStatus(snapshot.value("status").toMap());
    }
    if (!wasLoaded) {
        emit loadedChanged();
    }
    const auto pending = std::move(Pending_);
    Pending_.clear();
    for (const auto& [kind, payload] : pending) {
        if (kind == QStringLiteral("runtime")) {
            applyRuntime(payload);
        } else {
            applyEvent(kind, payload);
        }
    }
}

bool ChatModel::loadOlder() {
    if (!Loaded_ || !More_ || LoadingHistory_ || Items_.empty()) {
        return false;
    }
    setLoadingHistory(true);
    emit historyRequested(seqOf(Items_.front()));
    return true;
}

bool ChatModel::isAskedPage(qlonglong before) const {
    return Loaded_ && LoadingHistory_ && !Items_.empty() &&
           seqOf(Items_.front()) == before;
}

void ChatModel::applyHistory(qlonglong before, const QVariantMap& reply) {
    const auto rev = WholeNumber(reply.value("rev"));
    if (!isAskedPage(before) || !rev || *rev < ResetRev_) {
        return;
    }
    std::vector<QVariantMap> page = parseList(reply.value("items"));
    const qlonglong first = Items_.empty()
                                ? std::numeric_limits<qlonglong>::max()
                                : seqOf(Items_.front());
    page.erase(std::remove_if(page.begin(), page.end(),
                              [first](const QVariantMap& item) {
                                  return seqOf(item) >= first;
                              }),
               page.end());
    if (!page.empty()) {
        beginInsertRows({}, 0, static_cast<int>(page.size()) - 1);
        Items_.insert(Items_.begin(), std::make_move_iterator(page.begin()),
                      std::make_move_iterator(page.end()));
        endInsertRows();
        refreshLastUser();
    }
    setMore(IsTrue(reply, "more"));
    setLoadingHistory(false);
}

void ChatModel::historyFailed(qlonglong before) {
    if (isAskedPage(before)) {
        setLoadingHistory(false);
    }
}

}  // namespace roost::chat
