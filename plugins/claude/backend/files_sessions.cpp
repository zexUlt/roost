#include "claude/backend/files_sessions.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QSet>

#include <algorithm>

namespace roost::claude {

namespace {

constexpr int DEBOUNCE_MS = 100;

QString Key(const char* name) { return QString::fromLatin1(name); }

QString SubagentsDirectory(QString transcript) {
    if (transcript.endsWith(QStringLiteral(".jsonl"))) {
        transcript.chop(6);
    }
    return transcript + QStringLiteral("/subagents");
}

}  // namespace

struct FilesSessions::Entry {
    QString Id;
    int Opens = 0;
    QString Cwd;
    QString TranscriptId;
    QString Path;
    SessionFiles Files;
    TailState Main;
    std::map<QString, TailState> Subagents;
    QJsonObject Last;
};

FilesSessions::FilesSessions(Publish publish, QObject* parent)
    : QObject(parent), Publish_(std::move(publish)) {
    Debounce_.setSingleShot(true);
    Debounce_.setInterval(DEBOUNCE_MS);
    connect(&Debounce_, &QTimer::timeout, this, [this] {
        for (auto& [id, entry] : Entries_) {
            Refresh(*entry, true);
        }
        // A file that was replaced is no longer watched by its name.
        SyncWatcher();
    });
    const auto changed = [this] { Debounce_.start(); };
    connect(&Watcher_, &QFileSystemWatcher::fileChanged, this, changed);
    connect(&Watcher_, &QFileSystemWatcher::directoryChanged, this, changed);
}

FilesSessions::~FilesSessions() = default;

QString FilesSessions::ConfigDirectory() const {
    const QString configured = qEnvironmentVariable("CLAUDE_CONFIG_DIR");
    return configured.isEmpty() ? QDir::homePath() + QStringLiteral("/.claude")
                                : configured;
}

QString FilesSessions::PlansDirectory() const {
    return ConfigDirectory() + QStringLiteral("/plans");
}

QJsonObject FilesSessions::ToJson(const std::vector<SessionFile>& files) {
    QJsonArray array;
    for (const SessionFile& file : files) {
        QJsonObject entry{{Key("path"), file.Path},
                          {Key("mtime"), file.Mtime},
                          {Key("size"), file.Size}};
        if (file.Plan) {
            entry.insert(Key("kind"), QStringLiteral("plan"));
        }
        array.append(entry);
    }
    return {{Key("files"), array}};
}

// The transcript of the session: the folder of its cwd, else any folder of
// projects/ (as the chat finds it).
void FilesSessions::FindTranscript(Entry& entry) const {
    if (!entry.Path.isEmpty() && QFile::exists(entry.Path)) {
        return;
    }
    entry.Path.clear();
    if (!IsTranscriptId(entry.TranscriptId)) {
        return;
    }
    const QString name = entry.TranscriptId + QStringLiteral(".jsonl");
    const QString projects = ConfigDirectory() + QStringLiteral("/projects");
    const QString guess =
        projects + u'/' + MungedDirectory(entry.Cwd) + u'/' + name;
    if (QFile::exists(guess)) {
        entry.Path = guess;
        return;
    }
    const QDir directory(projects);
    for (const QString& folder :
         directory.entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        const QString candidate = directory.filePath(folder) + u'/' + name;
        if (QFile::exists(candidate)) {
            entry.Path = candidate;
            return;
        }
    }
}

void FilesSessions::Refresh(Entry& entry, bool publish) {
    const QString before = entry.Path;
    FindTranscript(entry);
    if (entry.Path != before) {
        // Another transcript (`/clear`): the list starts over.
        entry.Files.Clear();
        entry.Main = {};
        entry.Subagents.clear();
    }
    const auto restart = [&entry] {
        entry.Files.Clear();
        entry.Subagents.clear();
    };
    const auto feed = [&entry](QByteArrayView line) { entry.Files.Feed(line); };
    if (!entry.Path.isEmpty()) {
        ReadNewLines(entry.Path, entry.Main, restart, feed);
        const QDir directory(SubagentsDirectory(entry.Path));
        for (const QString& name : directory.entryList(
                 {QStringLiteral("agent-*.jsonl")}, QDir::Files)) {
            ReadNewLines(
                directory.filePath(name), entry.Subagents[name], [] {}, feed);
        }
    }
    const QJsonObject now =
        ToJson(entry.Files.List(entry.Cwd, PlansDirectory()));
    if (now == entry.Last) {
        return;
    }
    entry.Last = now;
    if (publish) {
        Publish_(QStringLiteral("claude.files.%1.changed").arg(entry.Id), now);
    }
}

// The transcript, its folder and the subagent files of every open session; a
// session with no transcript yet has the nearest folder that is there.
void FilesSessions::SyncWatcher() {
    QSet<QString> wanted;
    for (const auto& [id, entry] : Entries_) {
        if (entry->Path.isEmpty()) {
            QString directory = ConfigDirectory() +
                                QStringLiteral("/projects/") +
                                MungedDirectory(entry->Cwd);
            for (int up = 0; up < 3 && !QDir(directory).exists(); ++up) {
                directory = QFileInfo(directory).absolutePath();
            }
            if (QDir(directory).exists()) {
                wanted.insert(directory);
            }
            continue;
        }
        wanted.insert(entry->Path);
        wanted.insert(QFileInfo(entry->Path).absolutePath());
        const QDir subagents(SubagentsDirectory(entry->Path));
        if (subagents.exists()) {
            wanted.insert(subagents.path());
            for (const QString& name : subagents.entryList(
                     {QStringLiteral("agent-*.jsonl")}, QDir::Files)) {
                wanted.insert(subagents.filePath(name));
            }
        }
    }
    QStringList have = Watcher_.files();
    have += Watcher_.directories();
    QStringList stale;
    for (const QString& path : have) {
        if (!wanted.remove(path)) {
            stale.append(path);
        }
    }
    if (!stale.isEmpty()) {
        Watcher_.removePaths(stale);
    }
    if (!wanted.isEmpty()) {
        Watcher_.addPaths(wanted.values());
    }
}

void FilesSessions::OnListing(const std::vector<Session>& sessions) {
    Listing_ = sessions;
    for (auto it = Entries_.begin(); it != Entries_.end();) {
        const auto found = std::ranges::find(Listing_, it->first, &Session::Id);
        if (found == Listing_.end()) {
            it = Entries_.erase(it);
            continue;
        }
        Entry& entry = *it->second;
        entry.Cwd = found->WorkingDirectory;
        entry.TranscriptId = found->TranscriptId;
        Refresh(entry, true);
        ++it;
    }
    SyncWatcher();
}

plugin::jsonrpc::Result FilesSessions::Open(const QString& id) {
    const auto found = std::ranges::find(Listing_, id, &Session::Id);
    if (found == Listing_.end()) {
        return std::unexpected(plugin::jsonrpc::Error::FromCode(
            plugin::jsonrpc::EErrorCode::InvalidParams,
            QStringLiteral("no session %1 in the listing").arg(id)));
    }
    std::unique_ptr<Entry>& slot = Entries_[id];
    if (!slot) {
        slot = std::make_unique<Entry>();
        slot->Id = id;
        slot->Cwd = found->WorkingDirectory;
        slot->TranscriptId = found->TranscriptId;
        Refresh(*slot, false);
        SyncWatcher();
    }
    ++slot->Opens;
    return slot->Last;
}

bool FilesSessions::Close(const QString& id) {
    const auto it = Entries_.find(id);
    if (it == Entries_.end()) {
        return false;
    }
    if (--it->second->Opens <= 0) {
        Entries_.erase(it);
        SyncWatcher();
    }
    return true;
}

}  // namespace roost::claude
