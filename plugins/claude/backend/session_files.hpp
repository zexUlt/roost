#pragma once

#include <QByteArrayView>
#include <QHash>
#include <QSet>
#include <QString>

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <vector>

// The files that a session produced (design.md §7, "Файлы сессии"): the paths
// that its tool calls and their results name, kept if the file is there, under
// the cwd and not older than the record, and what its replies to the person
// name, in the cwd or not.
namespace roost::claude {

// The extensions of the files the session lists, lower case, no dot. The one
// place: the prefilter of the lines and the match of the paths read it.
inline constexpr std::array<std::string_view, 14> FILE_EXTENSIONS{
    "png", "jpg", "jpeg", "gif", "svg",  "md",  "markdown",
    "txt", "log", "json", "csv", "html", "htm", "pdf"};

// What roost-show may show besides FILE_EXTENSIONS: documents, data and media.
// An allow list, as the panel offers to open a listed file: nothing that the
// default app would run or install, no archive or disk image.
inline constexpr std::array<std::string_view, 18> SHOWN_EXTENSIONS{
    "docx", "xlsx", "pptx",    "odt",   "ods",  "odp", "rtf", "tsv", "yaml",
    "yml",  "xml",  "parquet", "ipynb", "webp", "mp4", "mov", "mp3", "wav"};

// What roost calls a path of a directory of projects/ of Claude Code: every
// character that is no ASCII letter or digit becomes "-".
QString MungedDirectory(const QString& cwd);
bool IsTranscriptId(const QString& text);

// The transcript <config>/projects/<munged cwd>/<id>.jsonl of a session, where
// <config> is $CLAUDE_CONFIG_DIR or ~/.claude. With `scan`, a miss there also
// looks in every other folder of projects/. Empty if there is none or `id` is
// no transcript id.
QString FindTranscriptFile(const QString& cwd, const QString& id, bool scan);

// A mounted volume; not local is a network share and the like.
struct Volume {
    QString Path;
    bool Local = true;
};

// The mount table, without asking any volume.
// shortcut: macOS only; on Linux it is empty, so a file of a network mount out
// of the cwd is read, and one of a dead mount holds up the list.
std::vector<Volume> MountedVolumes();

#ifdef Q_OS_DARWIN
inline constexpr bool GUARDED_FOLDERS = true;
#else
inline constexpr bool GUARDED_FOLDERS = false;
#endif

// Reading `path` (absolute and clean) may make macOS ask the person for a
// permission, or wait for a network: it is out of `cwd` and, with
// `guardedFolders`, in ~/Desktop, ~/Documents, ~/Downloads, ~/Library,
// /Volumes or /Network (in any case of letters), or the longest of `volumes`
// that holds it is not local. No disk is touched.
bool AsksPermission(const QString& path, const QString& home,
                    const QString& cwd, const std::vector<Volume>& volumes,
                    bool guardedFolders);

struct SessionFile {
    QString Path;
    // Milliseconds since the epoch.
    qint64 Mtime = 0;
    qint64 Size = 0;
    // A Markdown file of the plans folder of Claude Code, not of the cwd.
    bool Plan = false;
    // For a file of the job folder of the session: its path inside it, else
    // empty.
    QString JobPath;
    // What the session has for the person: a plan, a file that a reply names
    // or roost-show showed, or a picture of such a folder (design.md §7,
    // "Результаты").
    bool Result = false;
    bool operator==(const SessionFile&) const = default;
};

class SessionFiles {
public:
    static constexpr qsizetype MAX_FILES = 200;
    // The names kept: past that the oldest quarter is dropped, so the recent
    // files still come in (a path of a session is mentioned many times, not
    // many thousand).
    static constexpr qsizetype MAX_NAMES = 20'000;
    // List stats only the MAX_CHECKED names that were mentioned last.
    // shortcut: a file whose last mention is more than MAX_CHECKED different
    // names ago (a `find` that lists thousands) is not listed until a record
    // names it again; the list starts over with a new transcript.
    static constexpr qsizetype MAX_CHECKED = 2'000;
    // The pictures of all the named folders together, so that they leave room
    // for the files the tools name.
    static constexpr qsizetype MAX_FOLDER_PICTURES = 50;

    void Clear();

    // One line of a transcript or of a subagent transcript, without its
    // newline. No file is touched. Besides the calls and results, the
    // `plan_mode` attachment names the plan file (`planFilePath`), and so does
    // a reply: a `text` block of an `assistant` record that is not a
    // subagent's and has a `stop_reason` other than "tool_use". Of its text,
    // without the fenced code blocks, a whole inline code span, the target of
    // a link and a bare word outside such a span are names. The strings of the
    // input of `AskUserQuestion` (not a subagent's) are read the same way.
    // A line `roost-show: <absolute path>` in the result of a `Bash` call
    // whose command runs roost-show (at its start or after `&&`, `||`, `;`,
    // `|`, `(` or a newline; assignments and a path may precede the name)
    // shows that path, a subagent's too.
    // shortcut: the output of the other commands of the same call is read as
    // well, and a separator inside quotes counts.
    void Feed(QByteArrayView line);

    // The named files that are there now: regular, under `cwd` after
    // canonicalization (a `..` or a symlink out of it drops the path), with
    // an mtime not earlier than the first record that names them. Newest
    // first, at most MAX_FILES, the results kept first. A name of a reply is
    // taken against the cwd of its record and then `cwd`, and its file may be
    // as old as the first record fed. Such a file may lie out of `cwd`, unless
    // a part of its canonical path starts with a dot (the pair
    // `.claude/worktrees` of a worktree apart). A folder a reply names gives
    // the pictures directly in it by the same rules, MAX_FOLDER_PICTURES of
    // all folders, the folder named last and the newest first; `/`, the home,
    // the cwd and `configDir` give none (a shown cwd does give its pictures,
    // and shown folders are walked before the named ones). No file out of `cwd`
    // that AsksPermission is touched; `volumes` is MountedVolumes() unless a
    // test gives its own. A Markdown file of `configDir`/plans (the folder of
    // plans of Claude Code, the same rules) is kept too, whatever its place to
    // the cwd, and is a Plan. Nothing else under `configDir` is listed, though
    // the cwd holds it (a cwd of $HOME holds ~/.claude), but the job folder of
    // the session, `configDir`/jobs/`jobId` (subfolders too, the same rules),
    // whatever its place to the cwd; its files have JobPath. A shown file is a
    // result whatever its age, if its extension is in FILE_EXTENSIONS or
    // SHOWN_EXTENSIONS, and a shown folder gives its pictures whatever their
    // age; both lie where a file of a reply may. A name `$CLAUDE_JOB_DIR/x` or
    // `${CLAUDE_JOB_DIR}/x` is the job folder of the session, a leading `~/` is
    // the home. `state.json` and `timeline.jsonl` at the top of the job folder
    // are files of Claude Code and are not listed. shortcut: a script that
    // writes a file without naming it, a path after `cd sub &&`, a file copied
    // with `cp -p` (old mtime), a path with a space and a path built by another
    // variable or `~user` are not found; the list starts over with a new
    // transcript.
    std::vector<SessionFile> List(
        const QString& cwd, const QString& configDir = {},
        const QString& jobId = {},
        const std::optional<std::vector<Volume>>& volumes = {});

private:
    // The time of the first record that names a path (the file is not older
    // than it) and of the last (what List and the cap of the names order by),
    // ms.
    struct NameTimes {
        qint64 First = 0;
        qint64 Last = 0;
    };
    // The path as written.
    QHash<QString, NameTimes> Names_;
    // The names of the replies, apart from the others so that neither their
    // cap nor MAX_CHECKED drops them: {the path as written, the cwd of the
    // record} to the time of the last reply that has it. At most MAX_CHECKED.
    QHash<std::pair<QString, QString>, qint64> Replies_;
    // The paths roost-show printed, to the time of the last such result. At
    // most MAX_CHECKED.
    QHash<QString, qint64> Shown_;
    // Calls of `Bash` that run roost-show and have no result yet.
    QSet<QString> Shows_;
    // The same for the names with no listed extension, the possible folders:
    // apart, so that the other code spans of the replies drop no file.
    QHash<std::pair<QString, QString>, qint64> Folders_;
    // The pictures of a folder as last read, good while its mtime stays.
    struct Listing {
        qint64 Mtime = 0;
        // The files looked at; not Whole if the budget ended the read.
        qsizetype Looked = 0;
        bool Whole = false;
        QStringList Pictures;
    };
    // By canonical path; only the folders of the last List.
    QHash<QString, Listing> Listings_;
    // The time of the first record fed that has one.
    qint64 Started_ = 0;
    // Calls of tools whose results only list paths (Read, Grep, Glob).
    QSet<QString> Ignored_;
    // The time of a call whose result has not come: a file that the result
    // names was written between the two. A result drops its call; past
    // MAX_NAMES calls (results that were not parsed) the set starts over.
    QHash<QString, qint64> Calls_;
    void NoteReply(QString text, const QString& cwd, qint64 at);
    void NoteShown(const QStringList& output, qint64 at);
};

// Where the next ReadNewLines of a file starts.
struct TailState {
    unsigned long long Inode = 0;
    std::int64_t Offset = 0;
};

// Calls `line` for each whole line added to the file since the last call, up
// to its last newline; a line over 16 MiB is skipped. A file that is another
// one (inode) or shorter is read from the start, after `restarted`; a file
// that is not there gives nothing.
void ReadNewLines(const QString& path, TailState& state,
                  const std::function<void()>& restarted,
                  const std::function<void(QByteArrayView)>& line);

}  // namespace roost::claude
