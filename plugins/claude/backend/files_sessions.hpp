#pragma once

#include <QFileSystemWatcher>
#include <QJsonObject>
#include <QObject>
#include <QString>
#include <QTimer>

#include <chrono>
#include <cstddef>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <vector>

#include "claude/backend/agents.hpp"
#include "claude/backend/session_files.hpp"
#include "common/json_rpc.hpp"

namespace roost::claude {

// The files of the sessions that have a client (design.md §7, "Файлы
// сессии"): for each open session, the transcript and the transcripts of its
// subagents are read from where the last read stopped, the list of files is
// checked again at every change of them and at every listing, and a changed
// list is published as `claude.files.<session>.changed` {files}.
// The adapter runs it in a thread of its own: a first read is long.
class FilesSessions : public QObject {
    Q_OBJECT

public:
    using Publish =
        std::function<void(const QString& name, const QJsonObject& payload)>;

    // What was read of at most `maxWarm` closed sessions is kept, each for
    // `warmFor`, the oldest closed goes first.
    explicit FilesSessions(Publish publish, std::size_t maxWarm = 0,
                           std::chrono::milliseconds warmFor = {},
                           QObject* parent = nullptr);
    ~FilesSessions() override;

    // The sessions of the last successful run of `claude agents`; every open
    // session is checked again.
    void OnListing(const std::vector<Session>& sessions);

    // {files: [{path, mtime, size, kind?, jobPath?, result?}]}; InvalidParams
    // for a session that the listing does not have. Counts one open.
    plugin::jsonrpc::Result Open(const QString& id);
    // False for a session that is not open.
    bool Close(const QString& id);

    // What the watcher holds now (for the tests).
    QStringList Watched() const;
    // The watcher says `path` changed (a call of the tests, too).
    void OnChanged(const QString& path);

private:
    struct Entry;

    void Refresh(Entry& entry, bool publish);
    void Drop(QString id);
    void FindTranscript(Entry& entry) const;
    void SyncWatcher();
    QString ConfigDirectory() const;
    // shortcut: the `plansDirectory` setting is not read, the plans are in
    // the default folder, <config dir>/plans.
    static QJsonObject ToJson(const std::vector<SessionFile>& files);

    Publish Publish_;
    QFileSystemWatcher Watcher_;
    std::vector<Session> Listing_;
    std::map<QString, std::unique_ptr<Entry>> Entries_;
    std::size_t MaxWarm_;
    std::chrono::milliseconds WarmFor_;
    // The closed sessions of Entries_, the oldest closed first.
    std::deque<QString> Warm_;
};

}  // namespace roost::claude
