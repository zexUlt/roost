#pragma once

#include <QAbstractListModel>
#include <QList>
#include <QPair>
#include <QString>
#include <QVariantList>
#include <QVariantMap>

#include <vector>

namespace roost::chat {

// The list of items of one chat as QML sees it (module RoostChat), built from
// what the backend of an agent sends (07-agent-adapters.md §7 "Chat", ADR 015).
// It talks to Roost only through its invokables and signals: the panel
// subscribes to the events of the session and `<agent>.chat.runtime`, calls
// `awaitSnapshot()`, then the command `open`, and hands the answer and every
// event to the model. The model keeps no connection of its own.
//
// Rows are the items, ordered by `seq`, with the roles named as the fields of
// ParseItem. They change by inserts and dataChanged; a snapshot or `reset`
// is a model reset.
//
// The rules of `rev` (§7, "Commands and events"): the events of the session
// that come before the snapshot are kept; after it only those with `rev` above
// the snapshot's (and above the last one applied) count. `items` replaces the
// item with a `seq` it has, adds the one after the last, and skips the one
// before the first (it comes with a page of history). `reset` replaces the
// list. `status` and `runtime` replace the previous values. An item of a kind
// this model does not know is skipped.
class ChatModel : public QAbstractListModel {
    Q_OBJECT
    // The snapshot of `open` is in.
    Q_PROPERTY(bool loaded READ loaded NOTIFY loadedChanged)
    // The backend has items older than the first one here.
    Q_PROPERTY(bool more READ more NOTIFY moreChanged)
    // A page of history was asked for with loadOlder() and has not come.
    Q_PROPERTY(
        bool loadingHistory READ loadingHistory NOTIFY loadingHistoryChanged)
    // The `rev` of the last snapshot or event of the session that was applied.
    Q_PROPERTY(qlonglong rev READ rev NOTIFY revChanged)
    // The row of the last item of the user and its text; -1 and empty when the
    // list has none. The panel pins it above the feed once it has scrolled out.
    Q_PROPERTY(int lastUserRow READ lastUserRow NOTIFY lastUserChanged)
    Q_PROPERTY(QString lastUserText READ lastUserText NOTIFY lastUserChanged)
    // The same text as the bubble shows it: no `<pasted_content>` tags, no ">"
    // quote marks. `lastUserText` stays the original.
    Q_PROPERTY(QString lastUserShown READ lastUserShown NOTIFY lastUserChanged)
    // The state of the session from the last `status`: working, blocked, idle,
    // done, failed or removed; empty before the first. `detail` is what a
    // blocked session waits for, `problem` why the session is not read; both
    // are empty when the event has none.
    Q_PROPERTY(QString state READ state NOTIFY statusChanged)
    Q_PROPERTY(QString detail READ detail NOTIFY statusChanged)
    Q_PROPERTY(QString problem READ problem NOTIFY statusChanged)
    // The footer of the chat, from the same `status`: the permission mode as
    // the transcript names it and its label (empty for `default` and for none
    // yet; a mode that is not known is its own label). Both empty when the
    // event has none.
    Q_PROPERTY(QString mode READ mode NOTIFY statusChanged)
    Q_PROPERTY(QString modeName READ modeName NOTIFY statusChanged)
    // The display name of the model of the last answer (`Opus 5.6`).
    Q_PROPERTY(QString modelName READ modelName NOTIFY statusChanged)
    // The effort of the last answer, the context after it ({tokens, cacheRead,
    // window, compactWindow, usedPercentage}) and the plan limits ({fiveHour?,
    // sevenDay?}, each {usedPercentage, resetsAt}) from `status`; empty when
    // the event has none.
    Q_PROPERTY(QString effort READ effort NOTIFY statusChanged)
    // What setModel() and setEffort() take for this session, from `status`;
    // empty for an agent that cannot switch, or a model with no effort.
    Q_PROPERTY(QStringList models READ models NOTIFY statusChanged)
    Q_PROPERTY(QStringList efforts READ efforts NOTIFY statusChanged)
    Q_PROPERTY(QVariantMap context READ context NOTIFY statusChanged)
    Q_PROPERTY(QVariantMap limits READ limits NOTIFY statusChanged)
    // The background work of the session from `status`: the running subagents,
    // shells and monitors and those that ended a moment ago, each a map as the
    // backend sends it (07-agent-adapters.md, "Фоновая работа"); empty when the
    // event has none.
    Q_PROPERTY(QVariantList work READ work NOTIFY statusChanged)
    // The prompts that wait in the queue of Claude Code, from `status`: a map
    // {text} each, oldest first; empty when the event has none.
    Q_PROPERTY(QVariantList queued READ queued NOTIFY statusChanged)
    // The change of the model or effort that goes on, from `status`:
    // {kind: model|effort, to, state: pending|waiting|failed, text?}; empty
    // when there is none.
    Q_PROPERTY(QVariantMap switching READ switching NOTIFY statusChanged)
    // What the context is made of, from `status`: {state: idle|pending|failed,
    // rows?: [{name, tokens}], at?, count?}; empty for an agent that cannot
    // tell.
    Q_PROPERTY(QVariantMap categories READ categories NOTIFY statusChanged)
    // The card of the dialog that waits for the person, {} when none.
    Q_PROPERTY(QVariantMap dialog READ dialog NOTIFY statusChanged)
    // The status line of Claude Code from `status`: {rows, padding}, rows of
    // spans as the backend cut them (07-agent-adapters.md); empty when the
    // event has none.
    Q_PROPERTY(QVariantMap statusLine READ statusLine NOTIFY statusChanged)
    // The readiness of the reader of the agent from the last `runtime`:
    // consent, declined, installing, failed or ready; empty before the first.
    Q_PROPERTY(QString runtimeState READ runtimeState NOTIFY runtimeChanged)
    Q_PROPERTY(QString runtimeProblem READ runtimeProblem NOTIFY runtimeChanged)
    Q_PROPERTY(QString adapterVersion READ adapterVersion NOTIFY runtimeChanged)
    Q_PROPERTY(qlonglong downloadBytes READ downloadBytes NOTIFY runtimeChanged)
    // The bytes that came so far; 0 when the runtime has no count.
    Q_PROPERTY(qlonglong receivedBytes READ receivedBytes NOTIFY runtimeChanged)

public:
    explicit ChatModel(QObject* parent = nullptr);

    int rowCount(const QModelIndex& parent = {}) const override;
    QVariant data(const QModelIndex& index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    bool loaded() const { return Loaded_; }
    bool more() const { return More_; }
    bool loadingHistory() const { return LoadingHistory_; }
    qlonglong rev() const { return Rev_; }
    int lastUserRow() const { return LastUserRow_; }
    QString lastUserText() const { return LastUserText_; }
    QString lastUserShown() const { return LastUserShown_; }
    QString state() const { return State_; }
    QString detail() const { return Detail_; }
    QString problem() const { return Problem_; }
    QString mode() const { return Mode_; }
    QString modeName() const;
    QString modelName() const { return ModelName_; }
    QString effort() const { return Effort_; }
    QStringList models() const { return Models_; }
    QStringList efforts() const { return Efforts_; }
    QVariantMap context() const { return Context_; }
    QVariantMap limits() const { return Limits_; }
    QVariantList work() const { return Work_; }
    QVariantList queued() const { return Queued_; }
    QVariantMap switching() const { return Switching_; }
    QVariantMap categories() const { return Categories_; }
    QVariantMap dialog() const { return Dialog_; }
    QVariantMap statusLine() const { return StatusLine_; }
    QString runtimeState() const { return RuntimeState_; }
    QString runtimeProblem() const { return RuntimeProblem_; }
    QString adapterVersion() const { return AdapterVersion_; }
    qlonglong downloadBytes() const { return DownloadBytes_; }
    qlonglong receivedBytes() const { return ReceivedBytes_; }

    // Drops the kept events and starts keeping events again, for the next
    // `open`: the first one of the panel, the one after
    // `session.adapterStarted` or after a reconnect. The items stay on show
    // until the snapshot comes.
    Q_INVOKABLE void awaitSnapshot();

    // The answer of `open`: {rev, items, more, status?, runtime?}. Replaces the
    // list, then applies the kept events. Ignored with a warning when `rev` is
    // not a whole number from 0.
    Q_INVOKABLE void applySnapshot(const QVariantMap& snapshot);

    // An event of the session, `kind` its last name part: reset, items or
    // status, `payload` as published. Kept before the snapshot; another kind is
    // ignored.
    Q_INVOKABLE void applyEvent(const QString& kind,
                                const QVariantMap& payload);

    // `<agent>.chat.runtime`. It has no `rev`: applied on arrival, and before
    // the snapshot kept and applied right after it, because the last one that
    // came is the newest state whichever side of the snapshot it was sent.
    Q_INVOKABLE void applyRuntime(const QVariantMap& payload);

    // The row of the item with this `id` (the id of the call of a tool), -1
    // when the list has none: it may be in history that is not loaded.
    Q_INVOKABLE int rowOfItem(const QString& id) const;

    // Ask the panel for `setModel {model}` or `setEffort {effort}`: emit
    // modelRequested() or effortRequested(). The answer comes as `switching`.
    Q_INVOKABLE void setModel(const QString& model);
    Q_INVOKABLE void setEffort(const QString& effort);
    // Emits contextRequested(); the answer comes as `categories`.
    Q_INVOKABLE void readContext();

    // Asks for the page before the first item: emits historyRequested(before)
    // for the panel to run `history {before}`. False, and nothing emitted, when
    // there is nothing older, the snapshot is not in or a page is on its way.
    Q_INVOKABLE bool loadOlder();

    // The answer of `history {before}`: {rev, items, more}. Dropped when no
    // page was asked for (a reset since then took the request back), when
    // `before` is not the `seq` of the first item here (the page asked for is
    // another one: a reset and a new ask came between), or when its `rev` is
    // below the one of the last reset or snapshot: it was read from a list that
    // is gone. Of the items only those before the first one here are taken.
    Q_INVOKABLE void applyHistory(qlonglong before, const QVariantMap& reply);

    // The command `history {before}` failed: another page may be asked for.
    // Ignored when `before` is not the page on its way, so that the failure of
    // an old request does not release the new one.
    Q_INVOKABLE void historyFailed(qlonglong before);

signals:
    void loadedChanged();
    void moreChanged();
    void loadingHistoryChanged();
    void revChanged();
    void lastUserChanged();
    void statusChanged();
    void runtimeChanged();
    // The panel runs `history {before, limit: 200}` and answers with
    // applyHistory() or historyFailed().
    void historyRequested(qlonglong before);
    // The panel runs `setModel {model}` and `setEffort {effort}`.
    void modelRequested(const QString& model);
    void effortRequested(const QString& effort);
    void contextRequested();

private:
    using Items = std::vector<QVariantMap>;

    void replaceAll(const QVariantMap& payload);
    void applyItems(const QVariantList& raw);
    void applyStatus(const QVariantMap& payload);
    void setMore(bool more);
    void setLoadingHistory(bool loading);
    void setRev(qlonglong rev);
    void refreshLastUser();
    bool isAskedPage(qlonglong before) const;
    static qlonglong seqOf(const QVariantMap& item);

    Items Items_;
    bool Loaded_ = false;
    bool More_ = false;
    bool LoadingHistory_ = false;
    qlonglong Rev_ = 0;
    int LastUserRow_ = -1;
    QString LastUserText_;
    QString LastUserShown_;
    // The `rev` of the last snapshot or reset: older answers of `history` were
    // read from a list that is gone.
    qlonglong ResetRev_ = 0;
    // The events before the snapshot, in order of arrival: {kind, payload},
    // kind "runtime" for the runtime ones.
    QList<QPair<QString, QVariantMap>> Pending_;
    QString State_;
    QString Detail_;
    QString Problem_;
    QString Mode_;
    QString ModelName_;
    QString Effort_;
    QStringList Models_;
    QStringList Efforts_;
    QVariantMap Context_;
    QVariantMap Limits_;
    QVariantList Work_;
    QVariantList Queued_;
    QVariantMap Dialog_;
    QVariantMap Switching_;
    QVariantMap Categories_;
    QVariantMap StatusLine_;
    QString RuntimeState_;
    QString RuntimeProblem_;
    QString AdapterVersion_;
    qlonglong DownloadBytes_ = 0;
    qlonglong ReceivedBytes_ = 0;
};

}  // namespace roost::chat
