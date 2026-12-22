#pragma once

#include <QAbstractListModel>
#include <QHash>
#include <QJsonObject>
#include <QPointer>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QThreadPool>
#include <QUrl>
#include <QVariant>
#include <QVariantMap>

#include <functional>
#include <memory>
#include <optional>
#include <vector>

#include "sessions/model/list_state.hpp"
#include "sessions/model/merge_patch.hpp"
#include "sessions/model/session_rows.hpp"

namespace roost::sessions {

// The model of the sessions list as QML sees it (module RoostSessions): the
// rows of BuildRows over a source model of sessions, the cursor, and the
// store document `sessions` it keeps through ListState. It talks to Roost only
// through its properties and signals: `source` is any item model with the
// roles of Roost.sessions, the document comes in by restore() and goes out by
// saveRequested.
//
// Rows are headers and sessions, in the order of BuildRows. They change by
// removes, moves, inserts and dataChanged, never by a reset, except that a
// reset of the source is a reset here too. Nothing is written until the
// document was read (restore or readFailed) and never while the list is
// read-only.
//
// The cursor is a stop, a session or a folded header, kept by key. Rows
// appear only after the document was read and `source` is loaded.
class SessionsList : public QAbstractListModel {
    Q_OBJECT
    // Any item model with the roles agent, id, title, cwd, state, startedAt,
    // waitingSince, activeAt, ended.
    Q_PROPERTY(QAbstractItemModel* source READ source WRITE setSource NOTIFY
                   sourceChanged)
    // Whether the first list of the connection is in: the rows of a reset
    // source are taken only when it is.
    Q_PROPERTY(bool sourceLoaded READ sourceLoaded WRITE setSourceLoaded NOTIFY
                   sourceLoadedChanged)
    // The id of the panel in the window's layout: the view (query, tab,
    // archive, compact, opened, the last agent of the form) lives in the
    // document under it, so that two lists keep their own. Set before the
    // document is read; a later change is ignored. Empty: the view is the one
    // the document shares (`view`).
    Q_PROPERTY(QString instanceId READ instanceId WRITE setInstanceId NOTIFY
                   instanceIdChanged)
    // The open session, {agent, id} or null: never unread, kept by the tabs.
    Q_PROPERTY(QVariant opened READ opened WRITE setOpened NOTIFY openedChanged)
    // The document was read, or the read failed.
    Q_PROPERTY(bool ready READ ready NOTIFY readyChanged)
    // A write is in flight or waits to be sent, or a sync that may ask for one.
    Q_PROPERTY(bool saving READ saving NOTIFY savingChanged)
    // Nothing is written: the read failed or the document is of a newer
    // version. `problem` says why, or that a write failed.
    Q_PROPERTY(bool readOnly READ readOnly NOTIFY readOnlyChanged)
    Q_PROPERTY(QString problem READ problem NOTIFY problemChanged)
    Q_PROPERTY(QString query READ query WRITE setQuery NOTIFY queryChanged)
    // "all", "active" or "unread".
    Q_PROPERTY(QString tab READ tab WRITE setTab NOTIFY tabChanged)
    // "category", "waiting" or "recent": how the list orders the sessions;
    // the last two are flat, with no headers.
    Q_PROPERTY(
        QString sortMode READ sortMode WRITE setSortMode NOTIFY sortModeChanged)
    Q_PROPERTY(bool viewArchive READ viewArchive WRITE setViewArchive NOTIFY
                   viewArchiveChanged)
    Q_PROPERTY(bool compact READ compact WRITE setCompact NOTIFY compactChanged)
    // The agent last chosen in the form of a new session, kept in the view.
    Q_PROPERTY(
        QString newAgent READ newAgent WRITE setNewAgent NOTIFY newAgentChanged)
    // The mode last chosen in the form for each agent, {agent: mode id}, kept
    // in the view. An agent that never chose has no entry.
    Q_PROPERTY(QVariantMap newModes READ newModes NOTIFY newModesChanged)
    // The favorite directories for a new session, absolute paths, in the order
    // they were added, kept in the document and shared by all windows.
    Q_PROPERTY(QStringList favorites READ favorites NOTIFY favoritesChanged)
    // {all, active, unread}: the sessions of the archive view, before the tab
    // and the query.
    Q_PROPERTY(QVariantMap counts READ counts NOTIFY countsChanged)
    // The categories of the listed sessions, sorted.
    Q_PROPERTY(QStringList knownCategories READ knownCategories NOTIFY
                   knownCategoriesChanged)
    // The row of the cursor, or -1.
    Q_PROPERTY(int cursorRow READ cursorRow NOTIFY cursorChanged)
    // {agent, id} when the cursor is on a session, else null.
    Q_PROPERTY(QVariant cursorSession READ cursorSession NOTIFY cursorChanged)
    // The category of a folded header or of the cursor's session, else null.
    Q_PROPERTY(QVariant cursorCategory READ cursorCategory NOTIFY cursorChanged)

public:
    explicit SessionsList(QObject* parent = nullptr);
    ~SessionsList() override;

    // The roles of the source this model reads: the fields of sessions.list.
    static QStringList sourceRoleNames();

    int rowCount(const QModelIndex& parent = QModelIndex()) const override;
    QVariant data(const QModelIndex& index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    QString instanceId() const;
    void setInstanceId(const QString& instanceId);
    QAbstractItemModel* source() const;
    void setSource(QAbstractItemModel* source);
    bool sourceLoaded() const;
    void setSourceLoaded(bool loaded);
    QVariant opened() const;
    void setOpened(const QVariant& ref);
    bool ready() const;
    bool saving() const;
    bool readOnly() const;
    QString problem() const;
    QString query() const;
    void setQuery(const QString& query);
    QString tab() const;
    void setTab(const QString& tab);
    QString sortMode() const;
    void setSortMode(const QString& sort);
    bool viewArchive() const;
    void setViewArchive(bool archive);
    bool compact() const;
    void setCompact(bool compact);
    QString newAgent() const;
    void setNewAgent(const QString& agent);
    QVariantMap newModes() const;
    Q_INVOKABLE void setNewMode(const QString& agent, const QString& mode);
    QStringList favorites() const;
    QVariantMap counts() const;
    QStringList knownCategories() const;
    int cursorRow() const;
    QVariant cursorSession() const;
    QVariant cursorCategory() const;

    // The cursor. move: to the stop `step` stops away, not past the first or
    // the last. setCursorRow: to the stop on the row (a tap), false if the
    // row is no stop.
    // The source says that the listing of an agent is complete: the sessions
    // it changed have all been told. Ends the first-row default of the
    // cursor once every agent of the sessions the list shows has said so.
    Q_INVOKABLE void sourceListed(const QString& agent);
    Q_INVOKABLE void move(int step);
    Q_INVOKABLE bool setCursorRow(int row);
    // The row of a session {agent, id}, or -1; and the session of a row, null
    // on a header.
    Q_INVOKABLE int rowOf(const QVariant& ref) const;
    Q_INVOKABLE QVariant refAt(int row) const;
    // What the list knows of a session {agent, id}, whether or not a row
    // shows it (a folded category, the search, the other tab or view hide the
    // row): {category, title, archived}, null if it is not listed. The title is
    // the one the row shows: the name the user gave, else the agent's.
    Q_INVOKABLE QVariant sessionOf(const QVariant& ref) const;
    // The words of the second line of a waiting row, `now` ms since the epoch
    // (the panel's minute clock): see WaitingText.
    Q_INVOKABLE QString waitingText(qint64 since, qint64 now) const;

    // The working directory shortened for the second line of a row: see
    // ShortPath; the home is `QDir::homePath()`, the one ShownDirectory
    // takes.
    Q_INVOKABLE QString shortPath(const QString& path) const;

    // {agent, id} of the session that has waited longest (not archived, the
    // first of the source on a tie), null if none waits; `opened` ({agent, id}
    // or null) is the session the list has open: see OldestWaiting.
    Q_INVOKABLE QVariant oldestWaiting(const QVariant& opened) const;

    // Whether the source was reset and is not read again: the entries are
    // those from before the reset, and nothing may be picked from them.
    Q_INVOKABLE bool holding() const;

    // The sessions the list would show for the search text, whatever its own
    // query, tab and folds: those of the archive view it is in (the archived
    // ones in the archive view, the others outside it) that have every word
    // of the text in "title state category", as its own search has. Each is
    // {agent, id, title, cwd, state, category}, the title the one a row shows,
    // in the order of the source. None while the list shows nothing (the
    // document is not read, the source is not loaded). entriesChanged says
    // that the answer for some text may have changed.
    Q_INVOKABLE QVariantList search(const QString& text) const;

    // Folds, pins, tabs. A category is its name, "" the uncategorized.
    Q_INVOKABLE void toggleFold(const QString& category);
    // Folds or unfolds the category; nothing when it is so already.
    Q_INVOKABLE void setFolded(const QString& category, bool folded);
    Q_INVOKABLE void unfoldAll();
    Q_INVOKABLE void togglePin(const QString& category);
    Q_INVOKABLE void nextTab();
    // The next order, by category, waiting, recent, round.
    Q_INVOKABLE void nextSort();

    // Edits of a session {agent, id}; a session that is not listed (yet) is
    // fine. forget drops all the list knows of it after its deletion; reveal
    // clears the query, shows the All tab and the archive view the session is
    // in, unfolds its category and puts the cursor on it (false if it is not
    // listed).
    Q_INVOKABLE void setCategory(const QVariant& ref, const QString& name);
    Q_INVOKABLE void rename(const QVariant& ref, const QString& name);
    Q_INVOKABLE void setArchived(const QVariant& ref, bool archived);
    Q_INVOKABLE void forget(const QVariant& ref);
    Q_INVOKABLE bool reveal(const QVariant& ref);

    // The store. restore: the document, from a read or from a change of the
    // store (empty if there is none); the echo of our own write is ignored,
    // any other document is taken in, except the keys of ours that the store
    // has not got yet: those stay as they are and go out in the next write.
    // The write is a merge patch (saveRequested), so it touches only those
    // keys. readFailed: the read failed, the list works and is read-only.
    // saveFinished: the write that saveRequested asked for ended, with an
    // error text or an empty one. storeLost: the
    // connection to the store went; nothing is written until restore or
    // readFailed, so that a write of the state kept from before does not
    // overtake the read of the document at the next connection.
    Q_INVOKABLE void restore(const QVariantMap& document);
    Q_INVOKABLE void readFailed(const QString& error);
    Q_INVOKABLE void saveFinished(const QString& error);
    Q_INVOKABLE void storeLost();

    // The icon of an agent for the row of its session (agent_icon.hpp): a file
    // URL of the user's folder or a qrc URL of the bundled icon. Kept per
    // agent for the life of this list: the folder is read again when the panel
    // is created, not when a file appears.
    Q_INVOKABLE QUrl agentIcon(const QString& agent);

    // The bundled icon of an agent (or the bundled default): what the row
    // shows when the file of the user fails to load.
    Q_INVOKABLE QUrl bundledAgentIcon(const QString& agent) const;

    // The directory typed for a new session (directory.hpp): {path, problem},
    // the path with `~` expanded and the reason it is no directory to start
    // in, "" if it is one. shownDirectory is a path as the input shows it, the
    // home directory as `~`.
    Q_INVOKABLE QVariantMap checkDirectory(const QString& typed) const;
    Q_INVOKABLE QString shownDirectory(const QString& path) const;
    // Adds the directory typed in the form to the favorites, or removes it when
    // it is one (a favorite that no longer exists can be removed, not added).
    // Returns why it cannot be added, "" when done.
    Q_INVOKABLE QString toggleFavorite(const QString& typed);
    // The completion of `typed` (CompleteDirectory) and the existence of the
    // directories `paths` are read on the thread pool, not in the window's
    // thread: a slow or hung mount must not freeze it. The answers come as
    // signals, with the question they answer: {text, candidates, truncated}
    // and {path: exists}.
    Q_INVOKABLE void completeDirectory(const QString& typed);
    Q_INVOKABLE void probeDirectories(const QStringList& paths);

signals:
    void instanceIdChanged();
    void sourceChanged();
    void sourceLoadedChanged();
    void openedChanged();
    void readyChanged();
    void savingChanged();
    void readOnlyChanged();
    void problemChanged();
    void queryChanged();
    void tabChanged();
    void sortModeChanged();
    void viewArchiveChanged();
    void compactChanged();
    void newAgentChanged();
    void newModesChanged();
    void favoritesChanged();
    void directoryCompleted(const QString& typed, const QVariantMap& result);
    void directoriesProbed(const QVariantMap& exists);
    void countsChanged();
    void knownCategoriesChanged();
    void cursorChanged();
    // The sessions or their names, categories or archive view changed: the
    // rows were published again.
    void entriesChanged();
    // The merge patch (RFC 7386) that takes the last document of the store to
    // ours; one in flight, the next after saveFinished.
    void saveRequested(const QVariantMap& patch);

private:
    struct Exposed;

    void scheduleSync();
    void sync();
    void changing(const std::function<void()>& body);
    // The edit of a state: applies it, rebuilds the rows, asks for a save if
    // the document changed. Ignored until the document was read.
    void edit(const std::function<bool()>& apply);
    void publish(bool asReset, bool hold);
    void applySteps(const std::vector<Row>& rows);
    void reconcileCursor(const std::vector<QString>& oldStops, bool reset);
    void setCursor(const QString& key);
    void requestSave();
    void retrySave();
    void sendSave();
    // Our document: the last one of the store with our state written over it.
    std::optional<QJsonObject> currentDocument() const;
    // Dirty_ from the difference of currentDocument() and the last document.
    void refreshDirty();
    std::vector<SessionEntry> readSource() const;
    // The category of a listed session, nullopt if it is not listed.
    std::optional<QString> listedCategory(const QString& key) const;
    bool categoryListed(const QString& category) const;
    void syncBody();
    std::optional<QString> cursorCategoryOf() const;
    int indexOfRow(const QString& key) const;
    std::vector<QString> stops() const;
    Exposed snapshot() const;
    void announce(const Exposed& before);

    // The pool of the directory reads, private so that a hung mount occupies
    // at most its two threads and not those of the global pool. Pending* hold
    // the requests that are on it: a second one for the same text or path is
    // not queued behind a read that may never return.
    std::unique_ptr<QThreadPool> Pool_;
    QSet<QString> PendingCompletions_;
    QSet<QString> PendingProbes_;
    ListState State_;
    std::vector<Row> Rows_;
    TabCounts Counts_;
    QStringList Known_;
    QHash<QString, int> ShownColors_;
    QHash<QString, QUrl> AgentIcons_;

    QPointer<QAbstractItemModel> Source_;
    bool SourceLoaded_ = false;
    // The source was reset and its rows were not taken yet.
    bool ResetPending_ = false;
    bool SyncQueued_ = false;

    bool Ready_ = false;
    bool ReadFailed_ = false;
    QString ReadProblem_;
    QString SaveProblem_;
    // opened, set before the document was read.
    std::optional<QVariant> EarlyOpened_;

    QString CursorKey_;
    // The cursor was put on the first stop by sessions that appeared in an
    // empty list and the user has not touched the list since, nor has the
    // listing that brought them ended: it stays on the first stop while more
    // rows come in above it.
    bool CursorOnFirstByDefault_ = false;
    // The agents whose listing ended since the cursor was put there, and those
    // that ended and are not taken into account yet by a sync, which reads the
    // rows that came before the end.
    QSet<QString> ListedAgents_;
    QSet<QString> PendingListed_;

    bool InFlight_ = false;
    // The key paths where our document differs from the last one of the store:
    // edits not written, and those of the write in flight until it is in.
    QSet<KeyPath> Dirty_;
    // The last document of the store we know of, from a read, a change or our
    // own write. What the patches are made against.
    QJsonObject Stored_;
    // The store was lost and the document is not read again yet: the state
    // may be older than the store's, so it is not written.
    bool Reading_ = false;
    // The document the store has after the write in flight, until its change
    // event comes back or the answer does: roostd announces every successful
    // write, equal or not, and does so before it answers, so no echo outlives
    // its write. Gone when a document of another writer came in between.
    std::optional<QJsonObject> Echo_;
};

}  // namespace roost::sessions
