#pragma once

#include <QByteArrayView>
#include <QJsonObject>
#include <QString>
#include <QStringList>

#include <expected>
#include <optional>
#include <vector>

// What `claude agents --json --all` prints, read into the sessions the
// adapter tells roostd about (design.md §7).
namespace roost::claude {

struct Session {
    QString Id;
    QString Title;
    QString WorkingDirectory;
    // working, blocked, idle, done or failed.
    QString State;
    // Milliseconds since the epoch; 0 when unknown.
    qint64 StartedAt = 0;
    // When the session was last active, milliseconds since the epoch: the
    // mtime of its transcript (the adapter sets it, see Adapter::AddActivity),
    // else StartedAt; 0 when neither is known.
    qint64 ActiveAt = 0;
    // What a blocked, done or failed session waits for or did, from its
    // state.json (see ReadDetail); empty if unknown.
    QString Detail;
    // The listing names no process (no `pid`): the session has ended.
    bool Ended = false;
    // https URLs of the pull requests in `children` of its state.json.
    QStringList Prs;
    // For the chat only (design.md §7, "Chat Claude"), never sent to roostd:
    // `sessionId` of the transcript (see Adapter::AddJobState), what the
    // session waits for
    // (`waitingFor`), and `status` (`waiting`: a dialog is open).
    QString TranscriptId;
    QString WaitingFor;
    QString Status;

    // The fields roostd is told about; the three above are not among them.
    bool operator==(const Session& other) const {
        return Id == other.Id && Title == other.Title &&
               WorkingDirectory == other.WorkingDirectory &&
               State == other.State && StartedAt == other.StartedAt &&
               ActiveAt == other.ActiveAt && Detail == other.Detail &&
               Ended == other.Ended && Prs == other.Prs;
    }
};

// {id, state, title, cwd, startedAt?, activeAt?, ended?, detail?, prs?}, as
// agent.listSessions answers.
QJsonObject ToJson(const Session& session);

// The line of ~/.claude/jobs/<id>/state.json (jobsDir/<id>/state.json) that
// tells what the session needs or did: "detail", or for a done session with no
// detail "output.result". Empty with `problem` set if the file is missing or
// not JSON, or has neither key as a non-empty string; a session id that is not
// one path component gives no detail. The file is no documented interface of
// Claude Code.
QString ReadDetail(const QString& jobsDir, const QString& id,
                   const QString& state, QString& problem);

// What every listing takes from jobsDir/<id>/state.json.
struct JobState {
    // The https URLs of "children" whose "kind" is "pr", in file order.
    QStringList Prs;
    // "resumeSessionId": the current transcript of the session, which the
    // listing of one with no process does not name. Not checked to be an id.
    QString ResumeSessionId;
};

// Empty if the id is no directory name; nullopt if the file is missing or
// broken, so that the caller keeps what it knew.
std::optional<JobState> ReadJobState(const QString& jobsDir, const QString& id);

struct Listing {
    // Background sessions in the order Claude Code lists them.
    std::vector<Session> Sessions;
    // Entries skipped and states guessed, worth a line in the log.
    QStringList Warnings;
};

// Fails only if the output is not a JSON array.
//
// An entry is kept if its kind is "background" and it has a string id; a
// repeated id keeps the first entry. The title is the name, or the id if
// there is none. The state comes from "state": needs_input is blocked, done
// while "status" is busy is working, and an unknown one is idle.
std::expected<Listing, QString> ParseAgents(QByteArrayView output);

}  // namespace roost::claude
