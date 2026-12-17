#pragma once

#include <QByteArray>
#include <QByteArrayView>
#include <QDateTime>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QSet>
#include <QString>
#include <QStringList>

#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <set>
#include <utility>
#include <vector>

// The chat of a Claude session: what the `session/update` notifications of
// `_session/read` of claude-agent-acp turn into (design.md §7, "Chat Claude",
// the table of the parsing). Pure: no process, no file, no clock.
namespace roost::claude {

// The limits of one item (design.md §7, "Item"), in bytes of JSON after
// escaping.
inline constexpr std::size_t MAX_TEXT_BYTES = 256 * 1024;
inline constexpr std::size_t MAX_OUTPUT_BYTES = 64 * 1024;
inline constexpr std::size_t MAX_INPUT_BYTES = 64 * 1024;
inline constexpr std::size_t MAX_DIFF_FIELD_BYTES = 256 * 1024;
inline constexpr std::size_t MAX_DIFFS_BYTES = 512 * 1024;
inline constexpr int MAX_TITLE_CHARS = 200;
// The largest picture that is matched to a file (what Claude Code takes).
inline constexpr qint64 MAX_PICTURE_BYTES = 5LL * 1024 * 1024;
// All items of one session in memory, as JSON; more evicts the oldest.
inline constexpr std::size_t MAX_LIST_BYTES = 64ULL * 1024 * 1024;

// The text of the notice that stands for the evicted items.
inline constexpr const char* EVICTED_TEXT = "Earlier history is not loaded";

// What a line of the adapter's stdout is, as far as the list cares.
struct Line {
    enum class EKind { Update, Response, Malformed, Other };
    EKind Kind = EKind::Other;
    // The `update` of a `session/update` notification; for Update.
    QJsonObject Update;
    // The `sessionId` of the notification, for Update.
    QString SessionId;
};

// A `session/update` notification gives Update, a message with an `id` and no
// `method` gives Response, a line that is no JSON object Malformed (the caller
// logs it), anything else Other.
Line ParseLine(QByteArrayView line);

// A prompt that the person sent during a turn: Claude Code keeps it in the
// transcript as an attachment, and the adapter gives no update for it
// (design.md §7, "Chat Claude"). `Keys` are the `messageId` and `toolCallId`
// of the updates that come from the records after it, up to the first one
// that surely shows; the prompt goes before the first update with such a key.
struct QueuedPrompt {
    QString Uuid;
    // The content blocks of the prompt: `text`, `image`.
    QJsonArray Blocks;
    QSet<QString> Keys;
};

// The items one read builds, in the order of `seq`. Feed it the updates of a
// read in the order they came: a read from the start into a fresh list, a read
// by a cursor into the list it continues.
class ChatList {
public:
    // `maxBytes` is the cap of MAX_LIST_BYTES; tests lower it.
    explicit ChatList(std::size_t maxBytes = MAX_LIST_BYTES);

    // One `update` of a `session/update`. An update that is no item and no
    // change of one (design.md §7) leaves the list as it is.
    void Apply(const QJsonObject& update);

    // Tells that the session waits for a human (a `waitingFor` or `blocked` in
    // the listing): the last `tool` with status `pending` becomes `waiting`.
    // False puts a `waiting` one back to `pending`. The flag is kept, so
    // that Reapply after a read puts it on the call that is last by then.
    void SetWaiting(bool waiting);
    // Puts the kept waiting flag on the list again; after a read, which may
    // have brought a newer `pending` call or the result of the waiting one.
    void Reapply();

    // The items with `seq` from the first one that is still held, ascending.
    const std::deque<QJsonObject>& Items() const { return Items_; }
    // The items added or changed since the last call, ascending by `seq`.
    std::vector<QJsonObject> TakeChanged();
    // Lines for the log: an update with no call, a kind of update the list
    // does not know. One line per unknown kind for the life of the list.
    QStringList TakeWarnings();

    // The prompts of the transcript that the adapter does not give, all of
    // them, in the order of the file; the ones shown so far stay shown.
    void SetQueued(std::vector<QueuedPrompt> prompts);
    // Puts the prompts that are not shown yet after the last item: no update
    // came for the records after them.
    void FlushQueued();

    // Gives the image items of user messages that have no `imagePath` (no
    // "[Image: source: ...]" followed them, as with a prompt that Claude Code
    // queued) the file of `directory` that has the same bytes: the files that a
    // send of roost wrote. Only a picture file (png, jpg, gif, webp) of up to
    // MAX_PICTURE_BYTES with the size of the image is read. A picture that
    // finds no file (Claude Code re-encoded it, or it was pasted in the
    // terminal) is written there as `<uuid>.<ext>` from its own data (the uuid
    // is v5 of the SHA-1 of the bytes, the extension is of its media type), so
    // every picture that came with data gets a path. That file is looked for
    // first, by its name and size, with no listing and no hashing: a reread of
    // the transcript finds the files it wrote. The `[Image #N]` marks of the
    // message text that belong to pictures with a path go, one mark for each
    // picture, in order; any other text stays. With an empty `directory` the
    // data is dropped and nothing else happens.
    // A file is hashed once while its size and mtime stay; the directory is
    // listed only while an image waits for its file.
    void ResolvePictures(const QString& directory);
    // How many files ResolvePictures has hashed so far.
    int PictureHashCount() const { return PictureHashCount_; }

    // The `seq` the next new item gets.
    std::int64_t NextSeq() const { return NextSeq_; }

private:
    void Push(QJsonObject item);
    void Replaced(std::int64_t seq);
    void Evict();
    QJsonObject* Tool(const QString& id);
    void ApplyToolCall(const QJsonObject& update);
    void ApplyToolUpdate(const QJsonObject& update);
    // Shows the prompts up to the one that has `key`, if one has.
    void ShowQueuedBefore(const QString& key);
    void ShowQueued(const QueuedPrompt& prompt);

    std::size_t MaxBytes_;
    std::deque<QJsonObject> Items_;
    std::deque<std::size_t> Sizes_;
    std::size_t Bytes_ = 0;
    // `seq` of Items_.front().
    std::int64_t FirstSeq_ = 0;
    std::int64_t NextSeq_ = 0;
    // toolCallId -> seq of its item.
    QHash<QString, std::int64_t> Tools_;
    // `seq` of the plan item, -1 before the first plan.
    std::int64_t PlanSeq_ = -1;
    QSet<std::int64_t> Changed_;
    // `seq` of the tools with status `pending` or `waiting`.
    std::set<std::int64_t> OpenTools_;
    QStringList Warnings_;
    QSet<QString> UnknownKinds_;
    bool Waiting_ = false;
    // The `seq` of the image items of one message that have no path yet, in
    // order (the sources come after all the images, one for each), and the
    // `messageId` of that message. Empty when the item just before is not one
    // of them.
    std::deque<std::int64_t> ImagesWithoutPath_;
    QString ImageMessage_;
    // `seq` of an image item -> size, SHA-1 and file extension of its decoded
    // data, for ResolvePictures; the data itself is in ImageBytes_.
    struct ImageDigest {
        qint64 Size = 0;
        QByteArray Sha1;
        QString Extension;
    };
    std::map<std::int64_t, ImageDigest> ImageDigests_;
    // The decoded data of the images that have no path yet: ResolvePictures
    // writes them and drops them, with or without a directory.
    std::map<std::int64_t, QByteArray> ImageBytes_;
    // For each image item: the `seq` of the text item of its message (-1:
    // none) and the place of the picture among the pictures of the message,
    // which is the place of its `[Image #N]` mark among the marks of the text.
    struct ImageMark {
        std::int64_t Text = -1;
        int Index = 0;
    };
    std::map<std::int64_t, ImageMark> ImageMarks_;
    // (`seq` of a text item, place of a picture) whose mark is cut from it.
    std::set<std::pair<std::int64_t, int>> MarksRemoved_;
    QString ImageCountMessage_;
    int ImageCount_ = 0;
    QString TextMessage_;
    std::int64_t TextSeq_ = -1;
    void SetPicture(std::int64_t seq, const QString& path);
    struct PictureHash {
        qint64 Size = -1;
        QDateTime Mtime;
        QByteArray Digest;
    };
    // path -> SHA-1 of the file, for ResolvePictures.
    QHash<QString, PictureHash> PictureHashes_;
    int PictureHashCount_ = 0;
    std::vector<QueuedPrompt> Queued_;
    // Key of an update -> index in Queued_ of the first prompt that has it.
    QHash<QString, std::size_t> QueuedKeys_;
    // `Uuid` of the prompts that are shown.
    QSet<QString> QueuedShown_;
};

// What changes between the list a read gave before and the one a read from the
// start gave now.
struct ItemsDiff {
    // True: the new list does not continue the old one, and `Items` is all of
    // it. False: `Items` are the new and the changed ones.
    bool Reset = false;
    std::vector<QJsonObject> Items;
};

// The old list continues in the new one if every old item has the item of its
// `seq` in the new list with the same `id` and `kind` and, but for a `tool`,
// the same fields; a `tool` keeps `name` and `input` and may have its status,
// output and diffs changed. Anything else (an old item missing, a new list
// shorter) is a reset with all of `after`. Without a reset `Items` are the
// new items and the changed tools. An empty `before` is no reset.
ItemsDiff DiffItems(const std::deque<QJsonObject>& before,
                    const std::deque<QJsonObject>& after);

}  // namespace roost::claude
