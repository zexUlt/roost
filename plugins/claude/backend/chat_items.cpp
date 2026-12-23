#include "claude/backend/chat_items.hpp"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSaveFile>
#include <QUuid>

#include <algorithm>
#include <utility>

namespace roost::claude {

namespace {

QString Key(const char* name) { return QString::fromLatin1(name); }

// The extension of a picture file by its media type; a type that is not known
// is a `.png` (the loader reads the bytes, not the name).
QString PictureExtension(const QString& mime) {
    if (mime == QStringLiteral("image/jpeg")) {
        return QStringLiteral("jpg");
    }
    if (mime == QStringLiteral("image/gif")) {
        return QStringLiteral("gif");
    }
    if (mime == QStringLiteral("image/webp")) {
        return QStringLiteral("webp");
    }
    return QStringLiteral("png");
}

// Where a picture of these bytes is written: the name is of the bytes.
QString PicturePath(const QString& directory, const QByteArray& sha1,
                    const QString& extension) {
    return directory + QLatin1Char('/') +
           QUuid::createUuidV5(
               QUuid(QStringLiteral("6b0d6a58-5c3b-4a53-9a51-3f2f5c1a7b11")),
               sha1)
               .toString(QUuid::WithoutBraces) +
           QLatin1Char('.') + extension;
}

// Bytes one UTF-16 unit takes in JSON text: the UTF-8 of a unit of a surrogate
// pair is half of 4, and the escapes are the ones QJsonDocument writes.
std::size_t JsonBytes(QChar unit) {
    const char16_t c = unit.unicode();
    if (c == u'"' || c == u'\\' || c == u'\b' || c == u'\f' || c == u'\n' ||
        c == u'\r' || c == u'\t') {
        return 2;
    }
    if (c < 0x20) {
        return 6;
    }
    if (c < 0x80) {
        return 1;
    }
    return c < 0x800 ? 2 : (unit.isSurrogate() ? 2 : 3);
}

std::size_t JsonBytes(const QString& text) {
    std::size_t bytes = 0;
    for (const QChar unit : text) {
        bytes += JsonBytes(unit);
    }
    return bytes;
}

std::size_t JsonBytes(const QJsonObject& object) {
    return static_cast<std::size_t>(
        QJsonDocument(object).toJson(QJsonDocument::Compact).size());
}

// The longest start of `text` that takes at most `limit` bytes of JSON, never
// cut inside a surrogate pair. `truncated` is set if something was cut.
QString Limited(const QString& text, std::size_t limit, bool& truncated) {
    // The worst unit takes 6 bytes (a control character).
    if (static_cast<std::size_t>(text.size()) * 6 <= limit) {
        return text;
    }
    std::size_t bytes = 0;
    for (qsizetype i = 0; i < text.size(); ++i) {
        bytes += JsonBytes(text.at(i));
        if (bytes > limit) {
            // A high surrogate counted 2 of its pair's 4 bytes: take it back.
            truncated = true;
            const bool inPair = i > 0 && text.at(i).isLowSurrogate() &&
                                text.at(i - 1).isHighSurrogate();
            return text.left(inPair ? i - 1 : i);
        }
    }
    return text;
}

QString TextOfBlock(const QJsonObject& block, bool otherAsType) {
    const QString type = block.value(Key("type")).toString();
    if (type == QStringLiteral("text")) {
        return block.value(Key("text")).toString();
    }
    if (!otherAsType) {
        return {};
    }
    return type == QStringLiteral("image") ? QStringLiteral("[image]")
                                           : QStringLiteral("[%1]").arg(type);
}

// The path of "[Image: source: <path>]", the text block that follows an image
// block of a user message: absolute, short, and a file that is there. Nothing
// otherwise.
constexpr qsizetype MAX_PATH_CHARS = 4096;

QString ImageSourceOf(const QString& text) {
    static const QString PREFIX = QStringLiteral("[Image: source: ");
    if (!text.startsWith(PREFIX) || !text.endsWith(u']')) {
        return {};
    }
    const QString path =
        text.mid(PREFIX.size(), text.size() - PREFIX.size() - 1);
    if (path.isEmpty() || path.size() > MAX_PATH_CHARS ||
        !path.startsWith(u'/') || !QFileInfo(path).isFile()) {
        return {};
    }
    return path;
}

QString TitleOf(const QString& title) {
    qsizetype size = std::min<qsizetype>(title.size(), MAX_TITLE_CHARS);
    if (size < title.size() && title.at(size - 1).isHighSurrogate()) {
        --size;
    }
    return title.left(size);
}

QString StatusOf(const QString& status) {
    if (status == QStringLiteral("completed") ||
        status == QStringLiteral("failed")) {
        return status;
    }
    return QStringLiteral("pending");
}

QString ToolKindOf(const QString& kind) {
    static const QStringList KNOWN = {
        QStringLiteral("read"),   QStringLiteral("edit"),
        QStringLiteral("delete"), QStringLiteral("move"),
        QStringLiteral("search"), QStringLiteral("execute"),
        QStringLiteral("think"),  QStringLiteral("fetch"),
        QStringLiteral("other")};
    return KNOWN.contains(kind) ? kind : QStringLiteral("other");
}

bool IsOpen(const QJsonObject& item) {
    if (item.value(Key("kind")).toString() != QStringLiteral("tool")) {
        return false;
    }
    const QString status = item.value(Key("status")).toString();
    return status == QStringLiteral("pending") ||
           status == QStringLiteral("waiting");
}

// The text of a result: `rawOutput` as a string or as text blocks, which is
// what the tool printed. The `content` of the update is the same text in a
// markdown fence ("```console\nhello\n```"), so it is the way out only when
// there is no `rawOutput` text.
std::optional<QString> OutputOf(const QJsonObject& update) {
    const QJsonValue raw = update.value(Key("rawOutput"));
    QStringList parts;
    if (raw.isString()) {
        return raw.toString();
    }
    if (raw.isArray()) {
        for (const QJsonValue block : raw.toArray()) {
            parts.append(TextOfBlock(block.toObject(), false));
        }
        parts.removeAll(QString());
        if (!parts.isEmpty()) {
            return parts.join(u'\n');
        }
    }
    for (const QJsonValue entry : update.value(Key("content")).toArray()) {
        const QJsonObject object = entry.toObject();
        if (object.value(Key("type")).toString() == QStringLiteral("content")) {
            parts.append(
                TextOfBlock(object.value(Key("content")).toObject(), false));
        }
    }
    parts.removeAll(QString());
    if (parts.isEmpty()) {
        return std::nullopt;
    }
    return parts.join(u'\n');
}

// The `diff` blocks of `content`, within the limits; nullopt if there are no
// such blocks.
std::optional<QJsonArray> DiffsOf(const QJsonObject& update) {
    QJsonArray diffs;
    std::size_t total = 0;
    bool any = false;
    for (const QJsonValue entry : update.value(Key("content")).toArray()) {
        const QJsonObject block = entry.toObject();
        if (block.value(Key("type")).toString() != QStringLiteral("diff")) {
            continue;
        }
        any = true;
        const QString path = block.value(Key("path")).toString();
        const QJsonValue oldText = block.value(Key("oldText"));
        const QJsonValue newText = block.value(Key("newText"));
        const std::size_t oldBytes = JsonBytes(oldText.toString());
        const std::size_t newBytes = JsonBytes(newText.toString());
        QJsonObject diff{{Key("path"), path}};
        if (oldBytes > MAX_DIFF_FIELD_BYTES ||
            newBytes > MAX_DIFF_FIELD_BYTES ||
            total + oldBytes + newBytes > MAX_DIFFS_BYTES) {
            diff.insert(Key("truncated"), true);
        } else {
            total += oldBytes + newBytes;
            if (oldText.isString()) {
                diff.insert(Key("oldText"), oldText);
            }
            if (newText.isString()) {
                diff.insert(Key("newText"), newText);
            }
        }
        diffs.append(diff);
    }
    if (!any) {
        return std::nullopt;
    }
    return diffs;
}

bool SameCall(const QJsonObject& a, const QJsonObject& b) {
    return a.value(Key("name")) == b.value(Key("name")) &&
           a.value(Key("input")) == b.value(Key("input"));
}

}  // namespace

Line ParseLine(QByteArrayView line) {
    const QJsonDocument document = QJsonDocument::fromJson(line.toByteArray());
    if (!document.isObject()) {
        Line bad;
        bad.Kind = Line::EKind::Malformed;
        return bad;
    }
    const QJsonObject message = document.object();
    Line result;
    if (message.value(Key("method")).toString() ==
        QStringLiteral("session/update")) {
        const QJsonObject params = message.value(Key("params")).toObject();
        if (!params.value(Key("update")).isObject()) {
            return {};
        }
        result.Kind = Line::EKind::Update;
        result.Update = params.value(Key("update")).toObject();
        result.SessionId = params.value(Key("sessionId")).toString();
    } else if (!message.contains(Key("method")) &&
               message.contains(Key("id"))) {
        result.Kind = Line::EKind::Response;
    }
    return result;
}

ChatList::ChatList(std::size_t maxBytes) : MaxBytes_(maxBytes) {}

void ChatList::Push(QJsonObject item) {
    const std::int64_t seq = NextSeq_++;
    item.insert(Key("seq"), static_cast<double>(seq));
    if (!item.contains(Key("id"))) {
        item.insert(Key("id"), QStringLiteral("c%1").arg(seq));
    }
    if (item.value(Key("kind")).toString() == QStringLiteral("tool")) {
        Tools_.insert(item.value(Key("id")).toString(), seq);
    }
    Sizes_.push_back(JsonBytes(item));
    Bytes_ += Sizes_.back();
    if (IsOpen(item)) {
        OpenTools_.insert(seq);
    }
    Items_.push_back(std::move(item));
    Changed_.insert(seq);
    Evict();
}

void ChatList::Replaced(std::int64_t seq) {
    const auto index = static_cast<std::size_t>(seq - FirstSeq_);
    Bytes_ -= Sizes_[index];
    Sizes_[index] = JsonBytes(Items_[index]);
    Bytes_ += Sizes_[index];
    if (IsOpen(Items_[index])) {
        OpenTools_.insert(seq);
    } else {
        OpenTools_.erase(seq);
    }
    Changed_.insert(seq);
    Evict();
}

void ChatList::Evict() {
    if (Bytes_ <= MaxBytes_) {
        return;
    }
    std::int64_t last = -1;
    while (Bytes_ > MaxBytes_ && Items_.size() > 1) {
        const QJsonObject& item = Items_.front();
        if (item.value(Key("kind")).toString() == QStringLiteral("tool")) {
            Tools_.remove(item.value(Key("id")).toString());
        }
        last = FirstSeq_;
        OpenTools_.erase(last);
        ImageDigests_.erase(last);
        ImageBytes_.erase(last);
        ImageMarks_.erase(last);
        MarksRemoved_.erase(MarksRemoved_.lower_bound({last, 0}),
                            MarksRemoved_.lower_bound({last + 1, 0}));
        Changed_.remove(last);
        Bytes_ -= Sizes_.front();
        Sizes_.pop_front();
        Items_.pop_front();
        ++FirstSeq_;
    }
    if (last < 0) {
        return;
    }
    // One notice stands where the last evicted item was.
    QJsonObject notice{{Key("id"), QStringLiteral("evicted")},
                       {Key("seq"), static_cast<double>(last)},
                       {Key("kind"), QStringLiteral("notice")},
                       {Key("level"), QStringLiteral("info")},
                       {Key("text"), QString::fromLatin1(EVICTED_TEXT)}};
    Sizes_.push_front(JsonBytes(notice));
    Bytes_ += Sizes_.front();
    Items_.push_front(std::move(notice));
    --FirstSeq_;
    Changed_.insert(last);
}

QJsonObject* ChatList::Tool(const QString& id) {
    const auto found = Tools_.constFind(id);
    if (found == Tools_.constEnd()) {
        return nullptr;
    }
    return &Items_[static_cast<std::size_t>(found.value() - FirstSeq_)];
}

void ChatList::SetQueued(std::vector<QueuedPrompt> prompts) {
    Queued_ = std::move(prompts);
    QueuedKeys_.clear();
    for (std::size_t i = 0; i < Queued_.size(); ++i) {
        for (const QString& key : Queued_[i].Keys) {
            QueuedKeys_.insert(key, QueuedKeys_.value(key, i));
        }
    }
}

void ChatList::FlushQueued() {
    for (const QueuedPrompt& prompt : Queued_) {
        ShowQueued(prompt);
    }
}

void ChatList::ShowQueuedBefore(const QString& key) {
    const auto found = QueuedKeys_.constFind(key);
    if (found == QueuedKeys_.constEnd()) {
        return;
    }
    const std::size_t last = found.value();
    for (std::size_t i = 0; i <= last && i < Queued_.size(); ++i) {
        ShowQueued(Queued_[i]);
    }
}

void ChatList::ShowQueued(const QueuedPrompt& prompt) {
    if (QueuedShown_.contains(prompt.Uuid)) {
        return;
    }
    QueuedShown_.insert(prompt.Uuid);
    for (const QJsonValue block : prompt.Blocks) {
        const QJsonObject object = block.toObject();
        if (object.value(Key("type")).toString() == QStringLiteral("text") &&
            object.value(Key("text")).toString().isEmpty()) {
            continue;
        }
        Apply({{Key("sessionUpdate"), QStringLiteral("user_message_chunk")},
               {Key("content"), object},
               {Key("messageId"), prompt.Uuid}});
    }
}

void ChatList::SetPicture(std::int64_t seq, const QString& path) {
    Items_[static_cast<std::size_t>(seq - FirstSeq_)].insert(Key("imagePath"),
                                                             path);
    Replaced(seq);
    // The mark of the picture in the text of its message goes: the picture
    // shows in the feed. The n-th picture of a message has the n-th mark of
    // the marks that are left in the text; the text after those is the
    // person's, a string like a mark in it stays.
    const auto mark = ImageMarks_.find(seq);
    if (mark == ImageMarks_.end() || mark->second.Text < FirstSeq_ ||
        MarksRemoved_.contains({mark->second.Text, mark->second.Index})) {
        return;
    }
    const auto [textSeq, index] = mark->second;
    qsizetype wanted = index;
    for (auto it = MarksRemoved_.lower_bound({textSeq, 0});
         it != MarksRemoved_.end() && it->first == textSeq &&
         it->second < index;
         ++it) {
        --wanted;
    }
    QJsonObject& item = Items_[static_cast<std::size_t>(textSeq - FirstSeq_)];
    static const QRegularExpression MARK(
        QStringLiteral(R"(\[Image #\d+\]\s*)"));
    QString shown = item.value(Key("text")).toString();
    auto marks = MARK.globalMatch(shown);
    for (; wanted > 0 && marks.hasNext(); --wanted) {
        marks.next();
    }
    if (!marks.hasNext()) {
        return;
    }
    const auto found = marks.next();
    shown.remove(found.capturedStart(), found.capturedLength());
    item.insert(Key("text"), shown.trimmed());
    MarksRemoved_.insert({textSeq, index});
    Replaced(textSeq);
}

void ChatList::ResolvePictures(const QString& directory) {
    if (directory.isEmpty()) {
        ImageBytes_.clear();
        return;
    }
    // The file a write of these bytes made before (a reread of the transcript
    // starts with no hashes): its name and size are all that is looked at.
    bool listing = false;
    for (const auto& [seq, digest] : ImageDigests_) {
        if (seq < FirstSeq_ || seq >= NextSeq_ ||
            Items_[static_cast<std::size_t>(seq - FirstSeq_)].contains(
                Key("imagePath"))) {
            continue;
        }
        const QFileInfo known(
            PicturePath(directory, digest.Sha1, digest.Extension));
        if (known.isFile() && !known.isSymLink() &&
            known.size() == digest.Size) {
            SetPicture(seq, known.filePath());
        } else {
            listing = true;
        }
    }
    if (!listing) {
        ImageBytes_.clear();
        return;
    }
    // The extensions of PictureExtension; the cleanup of the files
    // (RemoveGoneImages) knows them too.
    const QFileInfoList files = QDir(directory).entryInfoList(
        {QStringLiteral("*.png"), QStringLiteral("*.jpg"),
         QStringLiteral("*.gif"), QStringLiteral("*.webp")},
        QDir::Files);
    for (const auto& [seq, digest] : ImageDigests_) {
        if (seq < FirstSeq_ || seq >= NextSeq_) {
            continue;
        }
        QJsonObject& item = Items_[static_cast<std::size_t>(seq - FirstSeq_)];
        if (item.contains(Key("imagePath"))) {
            continue;
        }
        for (const QFileInfo& file : files) {
            if (file.size() != digest.Size || file.isSymLink()) {
                continue;
            }
            // shortcut: keyed by size and mtime, a rewrite within the same
            // mtime tick is not noticed.
            PictureHash& cached = PictureHashes_[file.filePath()];
            if (cached.Mtime != file.lastModified() ||
                cached.Size != file.size()) {
                QFile opened(file.filePath());
                if (!opened.open(QIODevice::ReadOnly)) {
                    continue;
                }
                cached = {file.size(), file.lastModified(),
                          QCryptographicHash::hash(opened.readAll(),
                                                   QCryptographicHash::Sha1)};
                ++PictureHashCount_;
            }
            if (cached.Digest != digest.Sha1) {
                continue;
            }
            SetPicture(seq, file.filePath());
            break;
        }
    }
    // No file has the bytes: write them, so the feed has the picture.
    constexpr auto ownerOnly = QFileDevice::ReadOwner | QFileDevice::WriteOwner;
    for (const auto& [seq, bytes] : ImageBytes_) {
        if (seq < FirstSeq_ || seq >= NextSeq_ ||
            Items_[static_cast<std::size_t>(seq - FirstSeq_)].contains(
                Key("imagePath")) ||
            !QDir().mkpath(directory, ownerOnly | QFileDevice::ExeOwner)) {
            continue;
        }
        const ImageDigest& digest = ImageDigests_[seq];
        const QString path =
            PicturePath(directory, digest.Sha1, digest.Extension);
        // A file of another size is a torn one (a crash in the middle of a
        // write by a version that did not write atomically): it is replaced.
        if (QFileInfo(path).size() != bytes.size()) {
            QSaveFile out(path);
            // The temporary file of QSaveFile is made 0600; the mode is set
            // anyway, before the commit renames it into place.
            if (!out.open(QIODevice::WriteOnly) ||
                !out.setPermissions(ownerOnly) ||
                out.write(bytes) != bytes.size() || !out.commit()) {
                out.cancelWriting();
                continue;
            }
        }
        SetPicture(seq, path);
    }
    ImageBytes_.clear();
}

void ChatList::Apply(const QJsonObject& update) {
    const QString kind = update.value(Key("sessionUpdate")).toString();
    const QJsonObject content = update.value(Key("content")).toObject();
    if (!Queued_.empty()) {
        const QString messageId = update.value(Key("messageId")).toString();
        if (kind == QStringLiteral("user_message_chunk")) {
            // The adapter gives the prompt itself: nothing to add.
            QueuedShown_.insert(messageId);
        }
        if (kind == QStringLiteral("user_message_chunk") ||
            kind == QStringLiteral("agent_message_chunk") ||
            kind == QStringLiteral("agent_thought_chunk")) {
            ShowQueuedBefore(messageId);
        } else if (kind == QStringLiteral("tool_call")) {
            ShowQueuedBefore(update.value(Key("toolCallId")).toString());
        }
    }
    QJsonObject item;
    bool truncated = false;
    if (kind == QStringLiteral("user_message_chunk")) {
        const QString text = TextOfBlock(content, true);
        const QString messageId = update.value(Key("messageId")).toString();
        // The source of an image before it, in the same message: the first
        // image without a path gets it, and the text block is not an item of
        // its own. Claude Code writes all the images, then all the sources.
        if (const QString source = ImageSourceOf(text);
            !source.isEmpty() && !ImagesWithoutPath_.empty() &&
            ImageMessage_ == messageId && NextSeq_ > FirstSeq_ &&
            ImagesWithoutPath_.front() >= FirstSeq_) {
            const std::int64_t seq = ImagesWithoutPath_.front();
            ImagesWithoutPath_.pop_front();
            SetPicture(seq, source);
            return;
        }
        item.insert(Key("kind"), QStringLiteral("user"));
        if (text.startsWith(QStringLiteral("[Request interrupted by user"))) {
            item.insert(Key("kind"), QStringLiteral("notice"));
            item.insert(Key("level"), QStringLiteral("info"));
            item.insert(Key("text"), QStringLiteral("Interrupted"));
        } else if (text.startsWith(
                       QStringLiteral("This session is being continued from a "
                                      "previous conversation"))) {
            // The summary Claude Code writes for itself after a compaction,
            // as a message of the person. The update has no mark of it, only
            // the text; the messages before it stay.
            item.insert(Key("kind"), QStringLiteral("notice"));
            item.insert(Key("level"), QStringLiteral("info"));
            item.insert(Key("text"), QStringLiteral("Conversation compacted"));
        } else {
            item.insert(Key("text"), Limited(text, MAX_TEXT_BYTES, truncated));
        }
    } else if (kind == QStringLiteral("agent_message_chunk")) {
        item.insert(Key("kind"), QStringLiteral("assistant"));
        item.insert(Key("text"), Limited(TextOfBlock(content, true),
                                         MAX_TEXT_BYTES, truncated));
    } else if (kind == QStringLiteral("agent_thought_chunk")) {
        item.insert(Key("kind"), QStringLiteral("thinking"));
        item.insert(Key("text"), Limited(TextOfBlock(content, false),
                                         MAX_TEXT_BYTES, truncated));
    } else if (kind == QStringLiteral("plan")) {
        // Each update carries the whole list: it replaces the plan shown.
        QJsonArray entries;
        for (const QJsonValue entry : update.value(Key("entries")).toArray()) {
            const QJsonObject object = entry.toObject();
            const QString status = object.value(Key("status")).toString();
            entries.append(QJsonObject{
                {Key("content"), object.value(Key("content")).toString()},
                {Key("status"), status == QStringLiteral("completed") ||
                                        status == QStringLiteral("in_progress")
                                    ? status
                                    : QStringLiteral("pending")}});
        }
        // The plan goes to the end of the feed, where the update happened: the
        // old slot stays (the `seq` are consecutive) with no entries, which
        // the model does not show.
        if (PlanSeq_ >= FirstSeq_ && PlanSeq_ < NextSeq_) {
            QJsonObject& shown =
                Items_[static_cast<std::size_t>(PlanSeq_ - FirstSeq_)];
            if (shown.value(Key("kind")).toString() == QStringLiteral("plan")) {
                shown.insert(Key("entries"), QJsonArray());
                Replaced(PlanSeq_);
            }
        }
        PlanSeq_ = NextSeq_;
        item.insert(Key("kind"), QStringLiteral("plan"));
        item.insert(Key("entries"), entries);
    } else if (kind == QStringLiteral("tool_call")) {
        ApplyToolCall(update);
        return;
    } else if (kind == QStringLiteral("tool_call_update")) {
        ApplyToolUpdate(update);
        return;
    } else if (kind == QStringLiteral("session_info_update") ||
               kind == QStringLiteral("cursor_update") ||
               kind == QStringLiteral("available_commands_update") ||
               kind == QStringLiteral("current_mode_update")) {
        return;
    } else {
        if (!UnknownKinds_.contains(kind)) {
            UnknownKinds_.insert(kind);
            Warnings_.append(
                QStringLiteral("session/update \"%1\" is not known; dropped")
                    .arg(kind));
        }
        return;
    }
    if (truncated) {
        item.insert(Key("truncated"), true);
    }
    const bool isImageChunk =
        kind == QStringLiteral("user_message_chunk") &&
        item.value(Key("kind")).toString() == QStringLiteral("user") &&
        content.value(Key("type")).toString() == QStringLiteral("image");
    const QString messageOfChunk = update.value(Key("messageId")).toString();
    if (!isImageChunk || messageOfChunk != ImageMessage_) {
        ImagesWithoutPath_.clear();
    }
    if (isImageChunk) {
        ImagesWithoutPath_.push_back(NextSeq_);
        if (messageOfChunk != ImageCountMessage_) {
            ImageCountMessage_ = messageOfChunk;
            ImageCount_ = 0;
        }
        ImageMarks_[NextSeq_] = {TextMessage_ == messageOfChunk ? TextSeq_ : -1,
                                 ImageCount_++};
        // The data of the adapter is `data` (base64); a too big one is no
        // sent picture.
        const QString data = content.value(Key("data")).toString();
        if (!data.isEmpty() && data.size() <= MAX_PICTURE_BYTES * 4 / 3 + 4) {
            const QByteArray bytes = QByteArray::fromBase64(data.toLatin1());
            if (!bytes.isEmpty() && bytes.size() <= MAX_PICTURE_BYTES) {
                ImageDigests_[NextSeq_] = {
                    bytes.size(),
                    QCryptographicHash::hash(bytes, QCryptographicHash::Sha1),
                    PictureExtension(
                        content.value(Key("mimeType")).toString())};
                ImageBytes_[NextSeq_] = bytes;
            }
        }
    }
    ImageMessage_ = messageOfChunk;
    if (kind == QStringLiteral("user_message_chunk") &&
        item.value(Key("kind")).toString() == QStringLiteral("user") &&
        content.value(Key("type")).toString() == QStringLiteral("text")) {
        TextMessage_ = messageOfChunk;
        TextSeq_ = NextSeq_;
    }
    Push(std::move(item));
}

void ChatList::ApplyToolCall(const QJsonObject& update) {
    const QString id = update.value(Key("toolCallId")).toString();
    if (id.isEmpty()) {
        Warnings_.append(
            QStringLiteral("tool_call without toolCallId; dropped"));
        return;
    }
    if (Tool(id) != nullptr) {
        // The same call again: what it brings replaces what is there.
        ApplyToolUpdate(update);
        return;
    }
    const QString title = update.value(Key("title")).toString();
    const QString name = update.value(Key("_meta"))
                             .toObject()
                             .value(Key("claudeCode"))
                             .toObject()
                             .value(Key("toolName"))
                             .toString();
    QJsonObject item{
        {Key("id"), id},
        {Key("kind"), QStringLiteral("tool")},
        {Key("name"), name.isEmpty() ? TitleOf(title) : name},
        {Key("toolKind"), ToolKindOf(update.value(Key("kind")).toString())},
        {Key("title"), TitleOf(title)},
        {Key("input"), QJsonObject()},
        {Key("status"), StatusOf(update.value(Key("status")).toString())}};
    Push(std::move(item));
    ApplyToolUpdate(update);
}

void ChatList::ApplyToolUpdate(const QJsonObject& update) {
    const QString id = update.value(Key("toolCallId")).toString();
    QJsonObject* tool = Tool(id);
    if (tool == nullptr) {
        Warnings_.append(
            QStringLiteral(
                "tool_call_update for \"%1\", which has no call; dropped")
                .arg(id));
        return;
    }
    const std::int64_t seq = Tools_.value(id);
    const QJsonObject meta = update.value(Key("_meta"))
                                 .toObject()
                                 .value(Key("claudeCode"))
                                 .toObject();
    if (update.contains(Key("title"))) {
        tool->insert(Key("title"),
                     TitleOf(update.value(Key("title")).toString()));
    }
    if (update.contains(Key("kind"))) {
        tool->insert(Key("toolKind"),
                     ToolKindOf(update.value(Key("kind")).toString()));
    }
    if (meta.value(Key("toolName")).isString()) {
        tool->insert(Key("name"), meta.value(Key("toolName")));
    }
    if (update.value(Key("rawInput")).isObject()) {
        QJsonObject input = update.value(Key("rawInput")).toObject();
        if (JsonBytes(input) > MAX_INPUT_BYTES) {
            input = {};
            tool->insert(Key("truncated"), true);
        }
        tool->insert(Key("input"), input);
    }
    if (update.contains(Key("status"))) {
        tool->insert(Key("status"),
                     StatusOf(update.value(Key("status")).toString()));
    }
    // The `content` of a call that has no result yet is what the call shows
    // (the prompt of a subagent), not its result.
    const QString status = tool->value(Key("status")).toString();
    if (status == QStringLiteral("completed") ||
        status == QStringLiteral("failed")) {
        if (const std::optional<QString> output = OutputOf(update)) {
            bool truncated = false;
            tool->insert(Key("output"),
                         Limited(*output, MAX_OUTPUT_BYTES, truncated));
            if (truncated) {
                tool->insert(Key("truncated"), true);
            }
        }
    } else {
        tool->remove(Key("output"));
    }
    if (const std::optional<QJsonArray> diffs = DiffsOf(update)) {
        tool->insert(Key("diffs"), *diffs);
    }
    Replaced(seq);
}

void ChatList::SetWaiting(bool waiting) {
    Waiting_ = waiting;
    Reapply();
}

void ChatList::Reapply() {
    const std::int64_t target =
        Waiting_ && !OpenTools_.empty() ? *OpenTools_.rbegin() : -1;
    // Replaced changes OpenTools_ only by what the status says, which stays
    // an open one, so the set is walked by a copy.
    const std::vector<std::int64_t> open(OpenTools_.begin(), OpenTools_.end());
    for (const std::int64_t seq : open) {
        QJsonObject& item = Items_[static_cast<std::size_t>(seq - FirstSeq_)];
        const QString want = seq == target ? QStringLiteral("waiting")
                                           : QStringLiteral("pending");
        if (item.value(Key("status")).toString() != want) {
            item.insert(Key("status"), want);
            Replaced(seq);
        }
    }
}

std::vector<QJsonObject> ChatList::TakeChanged() {
    std::vector<std::int64_t> seqs(Changed_.begin(), Changed_.end());
    Changed_.clear();
    std::sort(seqs.begin(), seqs.end());
    std::vector<QJsonObject> items;
    for (const std::int64_t seq : seqs) {
        if (seq >= FirstSeq_) {
            items.push_back(Items_[static_cast<std::size_t>(seq - FirstSeq_)]);
        }
    }
    return items;
}

QStringList ChatList::TakeWarnings() { return std::exchange(Warnings_, {}); }

ItemsDiff DiffItems(const std::deque<QJsonObject>& before,
                    const std::deque<QJsonObject>& after) {
    ItemsDiff diff;
    auto seqOf = [](const QJsonObject& item) {
        return static_cast<std::int64_t>(item.value(Key("seq")).toDouble());
    };
    const std::int64_t first = after.empty() ? 0 : seqOf(after.front());
    auto sameAt = [&](const QJsonObject& old) -> const QJsonObject* {
        const std::int64_t index = seqOf(old) - first;
        if (index < 0 || index >= static_cast<std::int64_t>(after.size())) {
            return nullptr;
        }
        return &after[static_cast<std::size_t>(index)];
    };
    std::int64_t known = -1;
    for (const QJsonObject& old : before) {
        const QJsonObject* now = sameAt(old);
        const bool tool =
            old.value(Key("kind")).toString() == QStringLiteral("tool");
        if (now == nullptr || now->value(Key("id")) != old.value(Key("id")) ||
            now->value(Key("kind")) != old.value(Key("kind")) ||
            (tool ? !SameCall(old, *now) : old != *now)) {
            diff.Reset = true;
            diff.Items.assign(after.begin(), after.end());
            return diff;
        }
        known = seqOf(old);
    }
    for (const QJsonObject& now : after) {
        const std::int64_t seq = seqOf(now);
        if (seq > known) {
            diff.Items.push_back(now);
            continue;
        }
        // `before` has consecutive `seq`, so the old twin sits at an index.
        const std::int64_t index = seq - seqOf(before.front());
        if (index < 0 || before[static_cast<std::size_t>(index)] != now) {
            diff.Items.push_back(now);
        }
    }
    return diff;
}

}  // namespace roost::claude
