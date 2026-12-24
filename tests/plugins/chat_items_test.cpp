// The mapping of `session/update` to chat items (design.md §7, "Chat Claude"),
// on the streams the pinned claude-agent-acp gave for the transcripts of
// tests/fixtures/claude_acp/, and on synthetic updates for what no stream has.

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileDevice>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QMap>
#include <QRegularExpression>
#include <QString>
#include <QTemporaryDir>
#include <QTest>
#include <QTimeZone>

#include <fcntl.h>
#include <sys/stat.h>

#include <deque>

#include "claude/backend/acp_reader.hpp"
#include "claude/backend/chat_items.hpp"
#include "claude/backend/queued_prompts.hpp"

using namespace roost::claude;

namespace {

QString Fixture(const QString& relative) {
    return QStringLiteral(FIXTURES_DIR "/") + relative;
}

QByteArray ReadFile(const QString& path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

// The base64 data of the picture of the real record typed_image_real.jsonl.
QString RealPicture() {
    const QJsonObject record =
        QJsonDocument::fromJson(
            ReadFile(Fixture("claude_acp/typed_image_real.jsonl"))
                .split('\n')[0])
            .object();
    return record.value("message")
        .toObject()
        .value("content")
        .toArray()
        .at(1)
        .toObject()
        .value("source")
        .toObject()
        .value("data")
        .toString();
}

// The stdout lines of a captured stream; each read ends with its response.
std::vector<QList<QByteArray>> Reads(const QString& name) {
    std::vector<QList<QByteArray>> reads(1);
    for (const QByteArray& line :
         ReadFile(
             Fixture(QStringLiteral("claude_acp/%1.updates.ndjson").arg(name)))
             .split('\n')) {
        if (line.isEmpty()) {
            continue;
        }
        reads.back().append(line);
        if (ParseLine(line).Kind == Line::EKind::Response) {
            reads.emplace_back();
        }
    }
    reads.pop_back();
    return reads;
}

void ApplyRead(ChatList& list, const QList<QByteArray>& read) {
    for (const QByteArray& line : read) {
        const Line parsed = ParseLine(line);
        if (parsed.Kind == Line::EKind::Update) {
            list.Apply(parsed.Update);
        }
    }
}

// All the reads of a stream into one list.
ChatList Parsed(const QString& name) {
    ChatList list;
    for (const auto& read : Reads(name)) {
        ApplyRead(list, read);
    }
    return list;
}

// The fixture with "@IMAGE@" in the source of the image replaced by `source`;
// the real path of a file is that of the machine, so the fixture has none.
ChatList ParsedWithSource(const QString& name, const QString& source,
                          const QString& second = {}) {
    ChatList list;
    for (QList<QByteArray> read : Reads(name)) {
        for (QByteArray& line : read) {
            line.replace("@IMAGE2@", second.toUtf8());
            line.replace("@IMAGE@", source.toUtf8());
        }
        ApplyRead(list, read);
    }
    return list;
}

QJsonArray ToArray(const std::deque<QJsonObject>& items) {
    QJsonArray array;
    for (const QJsonObject& item : items) {
        array.append(item);
    }
    return array;
}

QJsonObject Chunk(const QString& kind, const QString& text) {
    return {{"sessionUpdate", kind},
            {"content", QJsonObject{{"type", "text"}, {"text", text}}}};
}

QJsonObject Call(const QString& id, const QString& status = "pending") {
    return {{"sessionUpdate", "tool_call"},
            {"toolCallId", id},
            {"_meta",
             QJsonObject{{"claudeCode", QJsonObject{{"toolName", "Bash"}}}}},
            {"rawInput", QJsonObject{{"command", "x"}}},
            {"status", status},
            {"title", "x"},
            {"kind", "execute"},
            {"content", QJsonArray()}};
}

QByteArray Record(const QJsonObject& record) {
    return QJsonDocument(record).toJson(QJsonDocument::Compact) + '\n';
}

QByteArray QueuedRecord(const QString& uuid, const QJsonValue& prompt) {
    return Record({{"type", "attachment"},
                   {"uuid", uuid},
                   {"attachment",
                    QJsonObject{{"type", "queued_command"},
                                {"prompt", prompt},
                                {"source_uuid", "src-" + uuid},
                                {"delivery_id", "delivery-" + uuid},
                                {"commandMode", "prompt"},
                                {"origin", QJsonObject{{"kind", "human"}}}}}});
}

QByteArray AssistantRecord(const QString& id, const QJsonObject& block) {
    return Record(
        {{"type", "assistant"},
         {"uuid", "a-" + id},
         {"message", QJsonObject{{"id", id}, {"content", QJsonArray{block}}}}});
}

QByteArray TextBlock(const QString& id, const QString& text) {
    return AssistantRecord(id, QJsonObject{{"type", "text"}, {"text", text}});
}

void WriteAll(const QString& path, const QByteArray& content) {
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
    file.write(content);
}

// The records of a transcript that start and end background work, in the
// shape Claude Code writes them (checked against ~/.claude/projects). Ids are
// made up.
QString Iso(qint64 ms) {
    return QDateTime::fromMSecsSinceEpoch(ms, QTimeZone::utc())
        .toString(Qt::ISODateWithMs);
}

QByteArray Compact(const QJsonObject& record) {
    return QJsonDocument(record).toJson(QJsonDocument::Compact);
}

QByteArray Use(const QString& name, const QString& id, const QJsonObject& input,
               qint64 at, bool sidechain = false) {
    return Compact(
        {{"type", "assistant"},
         {"isSidechain", sidechain},
         {"timestamp", Iso(at)},
         {"message", QJsonObject{{"model", "claude-opus-5-5"},
                                 {"role", "assistant"},
                                 {"content", QJsonArray{QJsonObject{
                                                 {"type", "tool_use"},
                                                 {"id", id},
                                                 {"name", name},
                                                 {"input", input}}}}}}});
}

QByteArray Result(const QString& id, const QJsonObject& named, qint64 at,
                  bool error = false) {
    return Compact(
        {{"type", "user"},
         {"isSidechain", false},
         {"timestamp", Iso(at)},
         {"toolUseResult", named},
         {"message",
          QJsonObject{{"role", "user"},
                      {"content", QJsonArray{QJsonObject{
                                      {"type", "tool_result"},
                                      {"tool_use_id", id},
                                      {"is_error", error},
                                      {"content", QJsonArray{QJsonObject{
                                                      {"type", "text"},
                                                      {"text", "ok"}}}}}}}}}});
}

// A `<task-notification>` as the `user` record that Claude Code writes; empty
// `toolUseId` and `status` leave their tags out.
QByteArray Notice(const QString& taskId, const QString& toolUseId,
                  const QString& status, const QString& summary, qint64 at,
                  const QString& event = {}, const QString& result = {}) {
    QString text = "<task-notification>\n<task-id>" + taskId + "</task-id>\n";
    if (!toolUseId.isEmpty()) {
        text += "<tool-use-id>" + toolUseId + "</tool-use-id>\n";
    }
    text +=
        "<output-file>/work/sample/tasks/" + taskId + ".output</output-file>\n";
    if (!status.isEmpty()) {
        text += "<status>" + status + "</status>\n";
    }
    text += "<summary>" + summary + "</summary>\n";
    if (!event.isEmpty()) {
        text += "<event>" + event + "</event>\n";
    }
    if (!result.isEmpty()) {
        text += "<result>" + result + "</result>\n";
    }
    text += "</task-notification>";
    return Compact(
        {{"type", "user"},
         {"isSidechain", false},
         {"timestamp", Iso(at)},
         {"origin", QJsonObject{{"kind", "task-notification"},
                                {"producer", "session-task"}}},
         {"message", QJsonObject{{"role", "user"}, {"content", text}}}});
}

// The same notification as the `queued_command` attachment.
QByteArray QueuedNotice(const QString& taskId, const QString& toolUseId,
                        const QString& status, const QString& summary,
                        qint64 at) {
    const QJsonObject user =
        QJsonDocument::fromJson(Notice(taskId, toolUseId, status, summary, at))
            .object();
    return Compact(
        {{"type", "attachment"},
         {"isSidechain", false},
         {"timestamp", Iso(at)},
         {"attachment",
          QJsonObject{{"type", "queued_command"},
                      {"commandMode", "task-notification"},
                      {"source_uuid", "src-" + taskId},
                      {"delivery_id", "delivery-" + taskId},
                      {"origin", QJsonObject{{"kind", "task-notification"},
                                             {"producer", "session-task"}}},
                      {"prompt", user.value("message")
                                     .toObject()
                                     .value("content")
                                     .toString()}}}});
}

// What Claude Code writes of a request it sent: the `tool_use` blocks that were
// sent before, after their results.
QByteArray Blob(const QString& name, const QString& id,
                const QJsonObject& input) {
    return Compact(
        {{"type", "api-request-blob"},
         {"message", QJsonObject{{"role", "assistant"},
                                 {"content", QJsonArray{QJsonObject{
                                                 {"type", "tool_use"},
                                                 {"id", id},
                                                 {"name", name},
                                                 {"input", input}}}}}}});
}

// The first record of a Claude Code process, and of a compaction.
QByteArray Context(qint64 at) {
    return Compact({{"type", "attachment"},
                    {"timestamp", Iso(at)},
                    {"attachment", QJsonObject{{"type", "session_context"}}}});
}

QByteArray Boundary(qint64 at) {
    return Compact({{"type", "system"},
                    {"subtype", "compact_boundary"},
                    {"timestamp", Iso(at)}});
}

// A `queue-operation` record in the shape of Claude Code 2.1.346; no content
// when `content` is empty. Hand-written after queued_waiting.jsonl.
QByteArray Op(const QByteArray& operation, const QString& content,
              const QByteArray& reason = {}) {
    // `type` first, as Claude Code writes it: the scan finds the record by it.
    QJsonObject rest{{"operation", QString::fromUtf8(operation)}};
    if (!content.isEmpty()) {
        rest.insert("content", content);
    }
    if (!reason.isEmpty()) {
        rest.insert("reason", QString::fromUtf8(reason));
    }
    QByteArray line = QJsonDocument(rest).toJson(QJsonDocument::Compact);
    line.replace(0, 1, "{\"type\":\"queue-operation\",");
    return line;
}

// A `user` record of the chain with the `promptSource` that Claude Code 2.1.346
// gives it.
QByteArray UserFrom(const QByteArray& source, const QString& text,
                    const QByteArray& origin = "human") {
    return QJsonDocument(
               QJsonObject{
                   {"parentUuid", "uuid-1"},
                   {"isSidechain", false},
                   {"promptSource", QString::fromUtf8(source)},
                   {"origin", QJsonObject{{"kind", QString::fromUtf8(origin)}}},
                   {"type", "user"},
                   {"message",
                    QJsonObject{{"role", "user"}, {"content", text}}},
                   {"uuid", "uuid-2"}})
        .toJson(QJsonDocument::Compact);
}

void FeedAll(QueuedPrompts& scanner, const QList<QByteArray>& lines) {
    for (const QByteArray& line : lines) {
        scanner.Feed(line);
    }
}

// The entries of the work as `kind:id` in order, `*` after the one that ended.
QStringList Work(const QueuedPrompts& scanner, qint64 now) {
    QStringList entries;
    for (const QJsonValue entry : scanner.Work().ToJson(now)) {
        const QJsonObject object = entry.toObject();
        entries.append(object.value("kind").toString() + ":" +
                       object.value("id").toString() +
                       (object.contains("endedAt") ? "*" : ""));
    }
    return entries;
}

QJsonObject WorkOf(const QueuedPrompts& scanner, qint64 now,
                   const QString& id) {
    for (const QJsonValue entry : scanner.Work().ToJson(now)) {
        if (entry.toObject().value("id").toString() == id) {
            return entry.toObject();
        }
    }
    return {};
}

QStringList TextsOf(const std::deque<QJsonObject>& items) {
    QStringList texts;
    for (const QJsonObject& item : items) {
        texts.append(item.value("text").toString());
    }
    return texts;
}

}  // namespace

class ChatItemsTest : public QObject {
    Q_OBJECT

private slots:
    void TheSharedFixturesAreWhatTheStreamsGive_data() {
        QTest::addColumn<QString>("stream");
        QTest::addColumn<QString>("expected");
        QTest::newRow("plain turn") << "plain_turn" << "claude_plain_turn";
        QTest::newRow("tool call") << "tool_call" << "claude_tool_call";
    }
    void TheSharedFixturesAreWhatTheStreamsGive() {
        QFETCH(QString, stream);
        QFETCH(QString, expected);
        const QJsonDocument want = QJsonDocument::fromJson(ReadFile(
            Fixture(QStringLiteral("chat/%1.items.json").arg(expected))));
        QVERIFY(want.isArray());
        ChatList list = Parsed(stream);
        QCOMPARE(ToArray(list.Items()), want.array());
        QVERIFY(list.TakeWarnings().isEmpty());
    }

    void ThinkingAndTheBlocksOfAUserKeepTheirOwnItems() {
        ChatList thinking = Parsed("thinking_turn");
        QCOMPARE(thinking.Items().size(), 3U);
        QCOMPARE(thinking.Items()[1].value("kind").toString(), "thinking");
        QCOMPARE(thinking.Items()[1].value("text").toString(),
                 "Neutral thinking.");
        // The chunks of one message are not merged: an image is an item.
        ChatList blocks = Parsed("user_blocks");
        QCOMPARE(blocks.Items().size(), 3U);
        QCOMPARE(blocks.Items()[1].value("kind").toString(), "user");
        QCOMPARE(blocks.Items()[1].value("text").toString(), "[image]");
        // No source of the image: no path to show.
        QVERIFY(!blocks.Items()[1].contains("imagePath"));
    }

    // "[Image: source: <path>]" after the image block of the same message
    // gives the image item its path, and is no item itself.
    void TheSourceOfAnImageIsItsPathAndNotAnItem() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath("a b#.png");
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("x");
        file.close();
        ChatList list = ParsedWithSource("user_image_source", path);
        QCOMPARE(list.Items().size(), 3U);
        QCOMPARE(list.Items()[1].value("kind").toString(), "user");
        QCOMPARE(list.Items()[1].value("text").toString(), "[image]");
        QCOMPARE(list.Items()[1].value("imagePath").toString(), path);
        QCOMPARE(list.Items()[2].value("kind").toString(), "assistant");
        QVERIFY(list.TakeWarnings().isEmpty());
        // The image item is among the changed ones of its seq.
        bool changed = false;
        for (const QJsonObject& item : list.TakeChanged()) {
            changed = changed || item.value("imagePath").toString() == path;
        }
        QVERIFY(changed);
    }

    // Two images: Claude Code writes both, then the two sources (seen with
    // claude 2.1.346); the first source is the first image's, the second the
    // second's.
    void TheNthSourceIsThePathOfTheNthImage() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QStringList paths;
        for (const QString& name : {"one.png", "two.png"}) {
            paths.append(dir.filePath(name));
            QFile file(paths.last());
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write("x");
        }
        ChatList list =
            ParsedWithSource("user_two_images_source", paths[0], paths[1]);
        QCOMPARE(list.Items().size(), 4U);
        QCOMPARE(list.Items()[0].value("kind").toString(), "user");
        QCOMPARE(list.Items()[1].value("text").toString(), "[image]");
        QCOMPARE(list.Items()[1].value("imagePath").toString(), paths[0]);
        QCOMPARE(list.Items()[2].value("text").toString(), "[image]");
        QCOMPARE(list.Items()[2].value("imagePath").toString(), paths[1]);
        QCOMPARE(list.Items()[3].value("kind").toString(), "assistant");
        QVERIFY(list.TakeWarnings().isEmpty());
    }

    void ASourceThatIsNotAFileHereStaysAText_data() {
        QTest::addColumn<QString>("source");
        QTest::newRow("missing") << "/no/such/dir/x.png";
        QTest::newRow("relative") << "x.png";
        QTest::newRow("directory") << QDir::tempPath();
    }
    void ASourceThatIsNotAFileHereStaysAText() {
        QFETCH(QString, source);
        ChatList list = ParsedWithSource("user_image_source", source);
        QCOMPARE(list.Items().size(), 4U);
        QCOMPARE(list.Items()[1].value("text").toString(), "[image]");
        QVERIFY(!list.Items()[1].contains("imagePath"));
        QCOMPARE(list.Items()[2].value("text").toString(),
                 "[Image: source: " + source + "]");
    }

    // A source that does not follow the image of its own message is text.
    void ASourceOfAnotherMessageIsNotTakenForTheImage() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath("a.png");
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.close();
        const QJsonObject image{
            {"sessionUpdate", "user_message_chunk"},
            {"content", QJsonObject{{"type", "image"}, {"data", "eA=="}}},
            {"messageId", "m1"}};
        QJsonObject source =
            Chunk("user_message_chunk", "[Image: source: " + path + "]");
        source.insert("messageId", "m2");
        ChatList other;
        other.Apply(image);
        other.Apply(source);
        QCOMPARE(other.Items().size(), 2U);
        QVERIFY(!other.Items()[0].contains("imagePath"));
        // Not the item right after the image either.
        source.insert("messageId", "m1");
        ChatList later;
        later.Apply(image);
        later.Apply(Chunk("agent_message_chunk", "between"));
        later.Apply(source);
        QCOMPARE(later.Items().size(), 3U);
        QVERIFY(!later.Items()[0].contains("imagePath"));
        // The same message does.
        ChatList same;
        same.Apply(image);
        same.Apply(source);
        QCOMPARE(same.Items().size(), 1U);
        QCOMPARE(same.Items()[0].value("imagePath").toString(), path);
    }

    void TheResultOfAToolChangesTheCallInPlace() {
        // The first read of the tail has the call, the second its result.
        const auto reads = Reads("tail");
        QCOMPARE(reads.size(), 2U);
        ChatList list;
        ApplyRead(list, reads[0]);
        QCOMPARE(list.TakeChanged().size(), 2U);
        QCOMPARE(list.Items()[1].value("status").toString(), "pending");
        QVERIFY(!list.Items()[1].contains("output"));
        ApplyRead(list, reads[1]);
        const std::vector<QJsonObject> changed = list.TakeChanged();
        QCOMPARE(changed.size(), 2U);
        QCOMPARE(changed[0].value("seq").toInt(), 1);
        QCOMPARE(changed[0].value("status").toString(), "completed");
        QCOMPARE(changed[0].value("output").toString(), "hello");
        QCOMPARE(changed[1].value("kind").toString(), "assistant");
        QCOMPARE(changed[1].value("seq").toInt(), 2);
    }

    void TheEditAndWriteDiffsComeFromTheCall() {
        ChatList edit = Parsed("edit_call");
        QCOMPARE(edit.Items().size(), 2U);
        const QJsonObject tool = edit.Items()[1];
        QCOMPARE(tool.value("name").toString(), "Edit");
        QCOMPARE(tool.value("toolKind").toString(), "edit");
        QCOMPARE(tool.value("title").toString(), "Edit a.txt");
        QCOMPARE(tool.value("status").toString(), "completed");
        QCOMPARE(tool.value("output").toString(),
                 "The file /work/project/a.txt has been updated.");
        const QJsonArray diffs = tool.value("diffs").toArray();
        QCOMPARE(diffs.size(), 1);
        QCOMPARE(diffs[0].toObject(),
                 (QJsonObject{{"path", "/work/project/a.txt"},
                              {"oldText", "old line\nkept line"},
                              {"newText", "new line\nkept line"}}));
        // Write has no old text: null in the update, no field in the item.
        const QJsonObject write = Parsed("write_call").Items()[1];
        QCOMPARE(write.value("diffs").toArray()[0].toObject(),
                 (QJsonObject{{"path", "/work/project/b.txt"},
                              {"newText", "first\nsecond\n"}}));
    }

    void ACallWithoutAResultStaysPending() {
        const QJsonObject tool = Parsed("tool_pending").Items()[1];
        QCOMPARE(tool.value("status").toString(), "pending");
        QVERIFY(!tool.contains("output"));
        QVERIFY(!tool.contains("diffs"));
    }

    void AFailedToolHasItsTextAsTheOutput() {
        const QJsonObject tool = Parsed("tool_error").Items()[1];
        QCOMPARE(tool.value("status").toString(), "failed");
        QCOMPARE(tool.value("output").toString(), "Exit code 1");
    }

    void TheOutputOfASubagentCallIsItsAnswerNotItsPrompt() {
        // `rawOutput` is a list of text blocks, and the `content` of the call
        // holds the prompt of the subagent. No update of the subagent is in
        // the stream, so the list is the call and the answer after it.
        ChatList list = Parsed("agent_call");
        QCOMPARE(list.Items().size(), 3U);
        QCOMPARE(list.Items()[1].value("name").toString(), "Agent");
        QCOMPARE(list.Items()[1].value("toolKind").toString(), "think");
        QCOMPARE(list.Items()[1].value("output").toString(),
                 "Neutral subagent answer.");
        QCOMPARE(list.Items()[2].value("kind").toString(), "assistant");
    }

    void APlanIsAnItemWithItsEntriesAndAStatusForEach() {
        ChatList list = Parsed("plan");
        QCOMPARE(list.Items().size(), 2U);
        const QJsonObject plan = list.Items()[1];
        QCOMPARE(plan.value("kind").toString(), "plan");
        QVERIFY(!plan.contains("text"));
        const QJsonArray entries = plan.value("entries").toArray();
        QCOMPARE(entries.size(), 3);
        QCOMPARE(entries[0].toObject().value("content").toString(),
                 "First step");
        QCOMPARE(entries[0].toObject().value("status").toString(), "completed");
        QCOMPARE(entries[1].toObject().value("status").toString(),
                 "in_progress");
        QCOMPARE(entries[2].toObject().value("content").toString(),
                 "Third step");
        QCOMPARE(entries[2].toObject().value("status").toString(), "pending");
    }

    // The update carries the whole list: it replaces the plan, in its place.
    // The plan goes to the end of the feed with each update; the old slot
    // keeps its `seq`, with no entries.
    void ASecondPlanMovesToTheEndAndTheOldOneIsEmpty() {
        const auto plan = [](const QString& status) {
            return QJsonObject{
                {"sessionUpdate", "plan"},
                {"entries", QJsonArray{QJsonObject{{"content", "Step"},
                                                   {"status", status}}}}};
        };
        const auto shown = [](const ChatList& list) {
            int count = 0;
            for (const QJsonObject& item : list.Items()) {
                count += item.value("kind").toString() == "plan" &&
                         !item.value("entries").toArray().isEmpty();
            }
            return count;
        };
        ChatList list;
        list.Apply(plan("pending"));
        list.Apply(Chunk("agent_message_chunk", "Between."));
        list.TakeChanged();
        list.Apply(plan("completed"));
        QCOMPARE(list.Items().size(), 3U);
        QCOMPARE(shown(list), 1);
        QCOMPARE(list.Items().back().value("kind").toString(), "plan");
        QCOMPARE(list.Items().back().value("seq").toInt(), 2);
        QCOMPARE(list.Items()
                     .back()
                     .value("entries")
                     .toArray()[0]
                     .toObject()
                     .value("status")
                     .toString(),
                 "completed");
        QVERIFY(list.Items()[0].value("entries").toArray().isEmpty());
        const std::vector<QJsonObject> changed = list.TakeChanged();
        QCOMPARE(changed.size(), 2U);
        QCOMPARE(changed[0].value("seq").toInt(), 0);
        QCOMPARE(changed[1].value("seq").toInt(), 2);
    }

    void APlanAfterItsOldSlotWasEvictedIsAppended() {
        ChatList list(1500);
        list.Apply(QJsonObject{
            {"sessionUpdate", "plan"},
            {"entries", QJsonArray{QJsonObject{{"content", "Step"},
                                               {"status", "pending"}}}}});
        for (int i = 0; i < 40; ++i) {
            list.Apply(Chunk("agent_message_chunk", QString(100, 'x')));
        }
        list.Apply(QJsonObject{
            {"sessionUpdate", "plan"},
            {"entries", QJsonArray{QJsonObject{{"content", "Step"},
                                               {"status", "completed"}}}}});
        int plans = 0;
        for (const QJsonObject& item : list.Items()) {
            plans += item.value("kind").toString() == "plan";
        }
        QCOMPARE(plans, 1);
        QCOMPARE(list.Items().back().value("kind").toString(), "plan");
        QCOMPARE(list.Items().back().value("seq").toInt(),
                 static_cast<int>(list.NextSeq()) - 1);
    }

    void TheSummaryAfterACompactionIsANoticeBetweenTheMessages() {
        ChatList list = Parsed("compact");
        QCOMPARE(list.Items().size(), 4U);
        QCOMPARE(list.Items()[0].value("kind").toString(), "user");
        QCOMPARE(list.Items()[1].value("text").toString(),
                 "Neutral sample text.");
        QCOMPARE(list.Items()[2].value("kind").toString(), "notice");
        QCOMPARE(list.Items()[2].value("level").toString(), "info");
        QCOMPARE(list.Items()[2].value("text").toString(),
                 "Conversation compacted");
        QCOMPARE(list.Items()[3].value("text").toString(),
                 "Neutral text after the compaction.");
        QVERIFY(list.TakeWarnings().isEmpty());
    }

    void AnInterruptedRequestIsANoticeAndItsToolFailed() {
        ChatList list = Parsed("interrupt");
        QCOMPARE(list.Items().size(), 3U);
        QCOMPARE(list.Items()[1].value("status").toString(), "failed");
        QCOMPARE(list.Items()[2].value("kind").toString(), "notice");
        QCOMPARE(list.Items()[2].value("level").toString(), "info");
        QCOMPARE(list.Items()[2].value("text").toString(), "Interrupted");
    }

    void AnInterruptWithoutForToolUseIsAlsoANotice() {
        ChatList list;
        list.Apply({{"sessionUpdate", "user_message_chunk"},
                    {"content",
                     QJsonObject{{"type", "text"},
                                 {"text", "[Request interrupted by user]"}}}});
        QCOMPARE(list.Items().size(), 1U);
        QCOMPARE(list.Items()[0].value("kind").toString(), "notice");
        QCOMPARE(list.Items()[0].value("text").toString(), "Interrupted");
    }

    void ARejectedQuestionIsAFailedCardAndANotice() {
        // Esc on AskUserQuestion: the call keeps its questions as the input,
        // fails with the refusal as the output, and the interrupt follows.
        ChatList list = Parsed("question_rejected");
        QCOMPARE(list.Items().size(), 3U);
        const QJsonObject tool = list.Items()[1];
        QCOMPARE(tool.value("kind").toString(), "tool");
        QCOMPARE(tool.value("name").toString(), "AskUserQuestion");
        QCOMPARE(tool.value("toolKind").toString(), "other");
        QCOMPARE(tool.value("status").toString(), "failed");
        QCOMPARE(
            tool.value("input").toObject().value("questions").toArray().size(),
            1);
        QVERIFY(tool.value("output").toString().startsWith(
            "The user doesn't want to proceed"));
        QCOMPARE(list.Items()[2].value("kind").toString(), "notice");
        QCOMPARE(list.Items()[2].value("text").toString(), "Interrupted");
        QVERIFY(list.TakeWarnings().isEmpty());
    }

    void AnAsyncAgentIsACompletedCardWithTheLaunchNoteAndNoSteps() {
        // The note is the whole output; the main session answers after the
        // end of the subagent with an assistant item like any other. The
        // task-notification entry (XML in a user message) is dropped by the
        // adapter: no user item carries it.
        ChatList list = Parsed("agent_async");
        QCOMPARE(list.Items().size(), 4U);
        const QJsonObject tool = list.Items()[1];
        QCOMPARE(tool.value("name").toString(), "Agent");
        QCOMPARE(tool.value("toolKind").toString(), "think");
        QCOMPARE(tool.value("status").toString(), "completed");
        QVERIFY(tool.value("output").toString().startsWith(
            "Async agent launched successfully"));
        QCOMPARE(list.Items()[2].value("kind").toString(), "assistant");
        QCOMPARE(list.Items()[3].value("kind").toString(), "assistant");
        QCOMPARE(list.Items()[3].value("text").toString(),
                 "Neutral text after the end of the agent.");
        for (const QJsonObject& item : list.Items()) {
            QVERIFY(item.value("kind").toString() != "user" ||
                    !item.value("text").toString().contains("<task-"));
        }
        QVERIFY(list.TakeWarnings().isEmpty());
    }

    void TheUpdatesThatAreNoItemsLeaveTheList() {
        ChatList list;
        for (const char* kind :
             {"session_info_update", "cursor_update",
              "available_commands_update", "current_mode_update"}) {
            list.Apply({{"sessionUpdate", kind}});
        }
        QVERIFY(list.Items().empty());
        QVERIFY(list.TakeWarnings().isEmpty());
    }

    void AnUnknownKindIsDroppedAndNamedOnce() {
        ChatList list;
        list.Apply({{"sessionUpdate", "usage_update"}});
        list.Apply({{"sessionUpdate", "usage_update"}});
        list.Apply({{"sessionUpdate", "other_update"}});
        QVERIFY(list.Items().empty());
        const QStringList warnings = list.TakeWarnings();
        QCOMPARE(warnings.size(), 2);
        QVERIFY(warnings[0].contains("usage_update"));
        QVERIFY(list.TakeWarnings().isEmpty());
    }

    void AnUpdateWithoutACallIsDroppedWithAWarning() {
        ChatList list;
        list.Apply({{"sessionUpdate", "tool_call_update"},
                    {"toolCallId", "toolu-9"},
                    {"status", "completed"}});
        QVERIFY(list.Items().empty());
        const QStringList warnings = list.TakeWarnings();
        QCOMPARE(warnings.size(), 1);
        QVERIFY(warnings[0].contains("toolu-9"));
    }

    void TheStatusesOfAcpAreTwoOfTheItem() {
        ChatList list;
        for (const char* status :
             {"in_progress", "pending", "completed", "failed", "x"}) {
            list.Apply(Call(status, status));
        }
        QStringList got;
        for (const QJsonObject& item : list.Items()) {
            got.append(item.value("status").toString());
        }
        QCOMPARE(got, (QStringList{"pending", "pending", "completed", "failed",
                                   "pending"}));
    }

    void ANameWithoutMetaIsTheTitleAndAnUnknownKindIsOther() {
        ChatList list;
        list.Apply({{"sessionUpdate", "tool_call"},
                    {"toolCallId", "t"},
                    {"title", "Read x"},
                    {"kind", "teleport"},
                    {"status", "pending"}});
        QCOMPARE(list.Items()[0].value("name").toString(), "Read x");
        QCOMPARE(list.Items()[0].value("toolKind").toString(), "other");
        QCOMPARE(list.Items()[0].value("input").toObject(), QJsonObject());
    }

    void TheTitleHasTwoHundredCharactersAtMost() {
        ChatList list;
        QJsonObject call = Call("t");
        call.insert("title", QString(300, QLatin1Char('a')));
        list.Apply(call);
        QCOMPARE(list.Items()[0].value("title").toString().size(), 200);
        // Not in the middle of a surrogate pair.
        call.insert("toolCallId", "u");
        call.insert("title", QString(199, QLatin1Char('a')) +
                                 QString::fromUtf8("\xF0\x9F\x98\x80"));
        list.Apply(call);
        QCOMPARE(list.Items()[1].value("title").toString(),
                 QString(199, QLatin1Char('a')));
    }

    void TheNameFromALongTitleHasTheLimitOfTheTitle() {
        ChatList list;
        list.Apply({{"sessionUpdate", "tool_call"},
                    {"toolCallId", "t"},
                    {"title", QString(300, QLatin1Char('a'))},
                    {"status", "pending"}});
        QCOMPARE(list.Items()[0].value("name").toString().size(), 200);
    }

    void TheSameCallAgainReplacesWhatItBringsInOneItem() {
        ChatList list;
        list.Apply(Call("t"));
        QJsonObject again = Call("t", "completed");
        again.insert("kind", "read");
        again.insert("_meta", QJsonObject{{"claudeCode",
                                           QJsonObject{{"toolName", "Read"}}}});
        again.insert("rawOutput", "done");
        list.Apply(again);
        QCOMPARE(list.Items().size(), 1U);
        const QJsonObject tool = list.Items()[0];
        QCOMPARE(tool.value("name").toString(), "Read");
        QCOMPARE(tool.value("toolKind").toString(), "read");
        QCOMPARE(tool.value("status").toString(), "completed");
        QCOMPARE(tool.value("output").toString(), "done");
    }

    void ACallWithoutAResultHasNoOutputWhateverItsContentShows() {
        // The content of a pending call is the prompt of a subagent.
        QJsonObject call = Call("t");
        call.insert("content",
                    QJsonArray{QJsonObject{
                        {"type", "content"},
                        {"content",
                         QJsonObject{{"type", "text"}, {"text", "prompt"}}}}});
        ChatList list;
        list.Apply(call);
        QVERIFY(!list.Items()[0].contains("output"));
    }

    void AnOutputOverTheLimitIsCutAndMarked() {
        ChatList list;
        list.Apply(Call("t"));
        QVERIFY(!list.Items()[0].contains("truncated"));
        list.Apply(
            {{"sessionUpdate", "tool_call_update"},
             {"toolCallId", "t"},
             {"status", "completed"},
             {"rawOutput", QString(MAX_OUTPUT_BYTES + 10, QLatin1Char('a'))}});
        QVERIFY(list.Items()[0].value("truncated").toBool());
    }

    void ATextIsNotCutInTheMiddleOfASurrogatePair() {
        // The high half fits, the low one does not.
        ChatList list;
        list.Apply(Chunk("agent_message_chunk",
                         QString(MAX_TEXT_BYTES - 2, QLatin1Char('a')) +
                             QString::fromUtf8("\xF0\x9F\x98\x80")));
        const QString text = list.Items()[0].value("text").toString();
        QCOMPARE(text, QString(MAX_TEXT_BYTES - 2, QLatin1Char('a')));
        QVERIFY(list.Items()[0].value("truncated").toBool());
    }

    void ATextOverTheLimitIsCutAndMarked_data() {
        QTest::addColumn<QString>("kind");
        QTest::addColumn<QString>("item");
        QTest::newRow("assistant") << "agent_message_chunk" << "assistant";
        QTest::newRow("user") << "user_message_chunk" << "user";
        QTest::newRow("thinking") << "agent_thought_chunk" << "thinking";
    }
    void ATextOverTheLimitIsCutAndMarked() {
        QFETCH(QString, kind);
        QFETCH(QString, item);
        ChatList list;
        // The quote is two bytes in JSON, so the limit is reached at half.
        list.Apply(Chunk(kind, QString(MAX_TEXT_BYTES, QLatin1Char('"'))));
        list.Apply(Chunk(kind, QString(MAX_TEXT_BYTES, QLatin1Char('a'))));
        list.Apply(Chunk(kind, QStringLiteral("short")));
        QCOMPARE(list.Items()[0].value("kind").toString(), item);
        QCOMPARE(list.Items()[0].value("text").toString().size(),
                 static_cast<qsizetype>(MAX_TEXT_BYTES / 2));
        QVERIFY(list.Items()[0].value("truncated").toBool());
        QCOMPARE(list.Items()[1].value("text").toString().size(),
                 static_cast<qsizetype>(MAX_TEXT_BYTES));
        QVERIFY(!list.Items()[1].contains("truncated"));
        QVERIFY(!list.Items()[2].contains("truncated"));
    }

    void TheOutputAndTheInputOfAToolHaveTheirLimits() {
        ChatList list;
        QJsonObject call = Call("t");
        call.insert("rawInput",
                    QJsonObject{{"command",
                                 QString(MAX_INPUT_BYTES, QLatin1Char('a'))}});
        list.Apply(call);
        QCOMPARE(list.Items()[0].value("input").toObject(), QJsonObject());
        QCOMPARE(list.Items()[0].value("title").toString(), "x");
        QVERIFY(list.Items()[0].value("truncated").toBool());
        list.Apply(
            {{"sessionUpdate", "tool_call_update"},
             {"toolCallId", "t"},
             {"status", "completed"},
             {"rawOutput", QString(MAX_OUTPUT_BYTES + 10, QLatin1Char('a'))}});
        QCOMPARE(list.Items()[0].value("output").toString().size(),
                 static_cast<qsizetype>(MAX_OUTPUT_BYTES));
    }

    void ADiffOverTheLimitKeepsOnlyItsPath() {
        const QString big(MAX_DIFF_FIELD_BYTES + 1, QLatin1Char('a'));
        QJsonObject call = Call("t");
        call.insert("content",
                    QJsonArray{QJsonObject{{"type", "diff"},
                                           {"path", "/a"},
                                           {"oldText", big},
                                           {"newText", "x"}},
                               QJsonObject{{"type", "diff"},
                                           {"path", "/b"},
                                           {"oldText", QJsonValue::Null},
                                           {"newText", "y"}}});
        ChatList list;
        list.Apply(call);
        const QJsonArray diffs = list.Items()[0].value("diffs").toArray();
        QCOMPARE(diffs.size(), 2);
        QCOMPARE(diffs[0].toObject(),
                 (QJsonObject{{"path", "/a"}, {"truncated", true}}));
        QCOMPARE(diffs[1].toObject(),
                 (QJsonObject{{"path", "/b"}, {"newText", "y"}}));
    }

    void TheDiffsTogetherHaveTheirLimitToo() {
        // Three of 200 KiB each: the third goes over 512 KiB.
        const QString part(200 * 1024, QLatin1Char('a'));
        QJsonArray blocks;
        for (const char* path : {"/a", "/b", "/c"}) {
            blocks.append(QJsonObject{
                {"type", "diff"}, {"path", path}, {"newText", part}});
        }
        QJsonObject call = Call("t");
        call.insert("content", blocks);
        ChatList list;
        list.Apply(call);
        const QJsonArray diffs = list.Items()[0].value("diffs").toArray();
        QCOMPARE(diffs.size(), 3);
        QVERIFY(diffs[0].toObject().contains("newText"));
        QVERIFY(diffs[1].toObject().contains("newText"));
        QCOMPARE(diffs[2].toObject(),
                 (QJsonObject{{"path", "/c"}, {"truncated", true}}));
    }

    void TheWaitingFlagMovesToTheLastPendingToolAndBack() {
        ChatList list;
        list.Apply(Call("a", "completed"));
        list.Apply(Call("b"));
        list.Apply(Call("c"));
        list.TakeChanged();
        list.SetWaiting(true);
        QCOMPARE(list.Items()[1].value("status").toString(), "pending");
        QCOMPARE(list.Items()[2].value("status").toString(), "waiting");
        QCOMPARE(list.TakeChanged().size(), 1U);
        // A newer call takes the wait over; the older one is pending again.
        list.Apply(Call("d"));
        list.Reapply();
        QCOMPARE(list.Items()[2].value("status").toString(), "pending");
        QCOMPARE(list.Items()[3].value("status").toString(), "waiting");
        list.SetWaiting(false);
        QCOMPARE(list.Items()[3].value("status").toString(), "pending");
        QCOMPARE(list.TakeChanged().size(), 2U);
        // Nothing pending: no card, nothing changes.
        ChatList done;
        done.Apply(Call("a", "completed"));
        done.TakeChanged();
        done.SetWaiting(true);
        QVERIFY(done.TakeChanged().empty());
    }

    void AResultEndsTheWait() {
        ChatList list;
        list.Apply(Call("a"));
        list.SetWaiting(true);
        list.Apply({{"sessionUpdate", "tool_call_update"},
                    {"toolCallId", "a"},
                    {"status", "completed"},
                    {"rawOutput", "done"}});
        list.Reapply();
        QCOMPARE(list.Items()[0].value("status").toString(), "completed");
        QCOMPARE(list.Items()[0].value("output").toString(), "done");
    }

    void AReadFromTheStartThatContinuesTheListGivesItems() {
        const auto reads = Reads("tail");
        ChatList before;
        ApplyRead(before, reads[0]);
        ChatList after;
        ApplyRead(after, reads[0]);
        ApplyRead(after, reads[1]);
        const ItemsDiff diff = DiffItems(before.Items(), after.Items());
        QVERIFY(!diff.Reset);
        // The call, whose result came, and the answer; the prompt is the same.
        QCOMPARE(diff.Items.size(), 2U);
        QCOMPARE(diff.Items[0].value("status").toString(), "completed");
        QCOMPARE(diff.Items[1].value("kind").toString(), "assistant");
        // The same list is no change.
        QVERIFY(DiffItems(after.Items(), after.Items()).Items.empty());
        QVERIFY(!DiffItems(after.Items(), after.Items()).Reset);
        // Nothing before: all of it, not a reset.
        const ItemsDiff first = DiffItems({}, after.Items());
        QVERIFY(!first.Reset);
        QCOMPARE(first.Items.size(), 3U);
    }

    void AShorterListOrAnotherPastIsAReset() {
        ChatList longer;
        longer.Apply(Chunk("user_message_chunk", "one"));
        longer.Apply(Chunk("agent_message_chunk", "two"));
        ChatList shorter;
        shorter.Apply(Chunk("user_message_chunk", "one"));
        ItemsDiff diff = DiffItems(longer.Items(), shorter.Items());
        QVERIFY(diff.Reset);
        QCOMPARE(diff.Items.size(), 1U);
        // Another text at the same place, or another call: not a continuation.
        ChatList edited;
        edited.Apply(Chunk("user_message_chunk", "One"));
        edited.Apply(Chunk("agent_message_chunk", "two"));
        QVERIFY(DiffItems(longer.Items(), edited.Items()).Reset);
        ChatList calls;
        calls.Apply(Call("a"));
        ChatList other;
        other.Apply(Call("b"));
        QVERIFY(DiffItems(calls.Items(), other.Items()).Reset);
        // A tool with another input is another call, even under the same id.
        ChatList changed;
        QJsonObject call = Call("a");
        call.insert("rawInput", QJsonObject{{"command", "y"}});
        changed.Apply(call);
        QVERIFY(DiffItems(calls.Items(), changed.Items()).Reset);
        // Likewise a tool of another name with the same input.
        ChatList renamed;
        QJsonObject named = Call("a");
        named.insert("_meta", QJsonObject{{"claudeCode",
                                           QJsonObject{{"toolName", "Read"}}}});
        renamed.Apply(named);
        QVERIFY(DiffItems(calls.Items(), renamed.Items()).Reset);
        // Everything gone.
        QVERIFY(DiffItems(longer.Items(), {}).Reset);
    }

    void TheOldestItemsOverTheCapAreOneNotice() {
        // A cap of three texts of 1 KiB: the fifth push evicts the first two.
        ChatList list(3500);
        for (int i = 0; i < 5; ++i) {
            list.Apply(
                Chunk("agent_message_chunk",
                      QString(1000, QLatin1Char(static_cast<char>('a' + i)))));
        }
        const std::deque<QJsonObject>& items = list.Items();
        QVERIFY(items.size() < 5U);
        QCOMPARE(items.front().value("kind").toString(), "notice");
        QCOMPARE(items.front().value("text").toString(),
                 "Earlier history is not loaded");
        QCOMPARE(items.back().value("seq").toInt(), 4);
        // The seq are in a row, the notice standing where the last evicted was.
        for (std::size_t i = 1; i < items.size(); ++i) {
            QCOMPARE(items[i].value("seq").toInt(),
                     items[i - 1].value("seq").toInt() + 1);
        }
        QCOMPARE(items.back().value("text").toString().at(0), QLatin1Char('e'));
        // The notice is a change like any: the reader gets it by its seq.
        const std::vector<QJsonObject> changed = list.TakeChanged();
        QVERIFY(!changed.empty());
        QCOMPARE(changed.front().value("id").toString(), "evicted");
        QCOMPARE(changed.front().value("seq").toInt(),
                 items.front().value("seq").toInt());
        // The tool whose call went is an update without a call.
        ChatList tools(3500);
        tools.Apply(Call("old"));
        for (int i = 0; i < 4; ++i) {
            tools.Apply(
                Chunk("agent_message_chunk", QString(1000, QLatin1Char('a'))));
        }
        tools.TakeWarnings();
        tools.Apply({{"sessionUpdate", "tool_call_update"},
                     {"toolCallId", "old"},
                     {"status", "completed"}});
        QCOMPARE(tools.TakeWarnings().size(), 1);
        // The list with evicted items continues in one that was read again
        // only if it is the same: a notice is not the item it replaced.
        ChatList again(3500);
        again.Apply(
            Chunk("agent_message_chunk", QString(1000, QLatin1Char('a'))));
        QVERIFY(DiffItems(list.Items(), again.Items()).Reset);
    }

    // The transcript queued_prompt.jsonl has the prompt of a person that came
    // during a turn, twice: the adapter gives no update for it.
    void TheQueuedPromptsOfATranscriptAreFound() {
        QueuedPrompts scanner;
        const std::vector<QueuedPrompt>& prompts =
            scanner.Scan(Fixture("claude_acp/queued_prompt.jsonl"));
        // The task notification and the prompt of a peer are no prompts.
        QCOMPARE(prompts.size(), 2U);
        QCOMPARE(prompts[0].Uuid, "src-4");
        QCOMPARE(prompts[0].Blocks.size(), 1);
        QCOMPARE(prompts[0].Blocks[0].toObject().value("text").toString(),
                 "Queued while working.");
        // The empty thinking is not shown, so its message and the call after
        // it are the keys; the keys end with the call.
        QCOMPARE(prompts[0].Keys, (QSet<QString>{"msg-2", "toolu-3"}));
        QCOMPARE(prompts[1].Uuid, "src-10");
        QCOMPARE(prompts[1].Blocks.size(), 2);
        QCOMPARE(prompts[1].Keys, (QSet<QString>{"msg-3"}));
    }

    // queued_waiting.jsonl (captured shapes): the prompt waits from its
    // `enqueue` and leaves with the `queued_command` attachment that the
    // `remove` named, not at the `remove` itself.
    void AnAbsorbedPromptWaitsUntilItsAttachment() {
        QFile file(Fixture("claude_acp/queued_waiting.jsonl"));
        QVERIFY(file.open(QIODevice::ReadOnly));
        const QList<QByteArray> lines = file.readAll().split('\n');
        QueuedPrompts scanner;
        QStringList seen;
        for (const QByteArray& line : lines) {
            if (line.isEmpty()) {
                continue;
            }
            scanner.Feed(line);
            seen.append(scanner.Waiting().join('|'));
        }
        // user, call, enqueue, result, remove, attachment, text.
        QCOMPARE(seen, (QStringList{"", "", "Queued while working.",
                                    "Queued while working.",
                                    "Queued while working.", "", ""}));
    }

    // An attachment written before its `remove` (the other order of the two
    // lines) still takes the waiting prompt with its text: no bubble stays.
    void AnAttachmentBeforeItsRemoveTakesTheWaitingPrompt() {
        QueuedPrompts scanner;
        FeedAll(scanner, {Op("enqueue", "First."), Op("enqueue", "Second.")});
        scanner.Feed(
            R"({"type":"attachment","uuid":"uuid-1","isSidechain":false,)"
            R"("attachment":{"type":"queued_command","source_uuid":"src-1",)"
            R"("commandMode":"prompt","origin":{"kind":"human"},)"
            R"("prompt":"Second."}})");
        QCOMPARE(scanner.Waiting(), (QStringList{"First."}));
    }

    // `dequeue` has no text; the user record that the queue gives says what
    // was taken: the one with its text, else the oldest.
    void AQueuedUserRecordTakesTheWaitingPrompt() {
        QueuedPrompts scanner;
        FeedAll(scanner, {Op("enqueue", "First."), Op("enqueue", "Second."),
                          Op("dequeue", {}), UserFrom("queued", "Second.")});
        QCOMPARE(scanner.Waiting(), (QStringList{"First."}));
        // An edit in the queue: no text matches, the oldest goes.
        scanner.Feed(UserFrom("queued", "First, edited."));
        QVERIFY(scanner.Waiting().isEmpty());
        // A queued record of a notification is no prompt of the person.
        scanner.Feed(Op("enqueue", "Third."));
        scanner.Feed(UserFrom("queued", "Notice.", "task-notification"));
        QCOMPARE(scanner.Waiting(), (QStringList{"Third."}));
    }

    void ThePromptsReturnedToTheInputOrStoppedAreNotWaiting() {
        QueuedPrompts scanner;
        FeedAll(scanner, {Op("enqueue", "First."), Op("enqueue", "Second."),
                          Op("popAll", "First.\nSecond.")});
        QVERIFY(scanner.Waiting().isEmpty());
        FeedAll(scanner, {Op("enqueue", "Third."),
                          Op("remove", "Third.", "agent_stopped")});
        QVERIFY(scanner.Waiting().isEmpty());
        FeedAll(scanner,
                {Op("enqueue", "Fourth."), UserFrom("typed", "Fifth.")});
        QVERIFY(scanner.Waiting().isEmpty());
    }

    void NotificationsAndPeerMessagesAreNotWaitingPrompts() {
        QueuedPrompts scanner;
        FeedAll(scanner, {Op("enqueue",
                             "<task-notification>\n<task-id>t</task-id>\n"
                             "</task-notification>"),
                          Op("enqueue",
                             "<agent-message from=\"a1\">Hi.</agent-message>"),
                          Op("enqueue", {}), Op("enqueue", "Mine.")});
        QCOMPARE(scanner.Waiting(), (QStringList{"Mine."}));
    }

    void TheWaitingListIsBounded() {
        QueuedPrompts scanner;
        for (int i = 0; i < 30; ++i) {
            scanner.Feed(Op("enqueue", QString::number(i).toUtf8()));
        }
        scanner.Feed(Op("enqueue", QByteArray(5000, 'x')));
        QCOMPARE(scanner.Waiting().size(), 20);
        QCOMPARE(scanner.Waiting().first(), "11");
        QCOMPARE(scanner.Waiting().last().size(), 2000);
    }

    // queued_real.jsonl has the queue as Claude Code 2.1.346 writes it: with
    // source_uuid and delivery_id, and the adapter gives the prompts of a
    // person for it, under the messageId of the source_uuid. Each prompt is
    // shown once; the peer, the coordinator and the notification are none.
    void ARealQueuedPromptIsShownOnceThoughTheAdapterGivesIt() {
        QueuedPrompts scanner;
        const std::vector<QueuedPrompt>& prompts =
            scanner.Scan(Fixture("claude_acp/queued_real.jsonl"));
        QCOMPARE(prompts.size(), 2U);
        ChatList list;
        list.SetQueued(prompts);
        for (const auto& read : Reads("queued_real")) {
            ApplyRead(list, read);
        }
        list.FlushQueued();
        QStringList texts;
        for (const QJsonObject& item : list.Items()) {
            if (item.value("kind").toString() == "user") {
                texts.append(item.value("text").toString());
            }
        }
        QCOMPARE(texts.filter("Queued while working.").size(), 1);
        QCOMPARE(texts.filter("Queued with a picture").size(), 1);
        QCOMPARE(texts.filter("[image]").size(), 1);
        QVERIFY(list.TakeWarnings().isEmpty());
    }

    // The pasted block of a prompt keeps its tags as Claude Code writes them,
    // the closing one with the id again.
    void APastedBlockStaysInThePromptAsWritten() {
        const ChatList list = Parsed("pasted_text");
        QCOMPARE(list.Items()[0].value("text").toString(),
                 "Neutral text before <pasted_content id=\"paste-1\">Neutral "
                 "pasted text.\nSecond line.</pasted_content "
                 "id=\"paste-1\"> and after.");
    }

    // Models and usage of a long session: the synthetic message of an error
    // is not the model of the session, the usage is the last real one, over
    // the 200k tokens of the window of the status line.
    void TheModelAndTheUsageOverTheWindowAreTheLastRealOnes() {
        QueuedPrompts scanner;
        scanner.Scan(Fixture("claude_acp/big_usage.jsonl"));
        QCOMPARE(scanner.Model(), "claude-sonnet-5");
        QCOMPARE(scanner.Turns(), 2);
        QVERIFY(scanner.Usage().has_value());
        QCOMPARE(scanner.Usage()->CacheRead, 250000);
        QCOMPARE(scanner.Usage()->CacheCreation, 100);
        QCOMPARE(scanner.Usage()->Output, 50);
    }

    // The end of background work as the main transcript has it: the notices
    // come as user records with an origin and every child tag.
    void TheNoticesOfARealTranscriptEndTheWork() {
        const QList<QByteArray> lines =
            ReadFile(Fixture("claude_acp/notice_real.jsonl")).split('\n');
        QueuedPrompts scanner;
        // The shell and the subagent run, the shell failed with exit 1, and
        // the notice of the subagent that waits for its own work ends
        // nothing: lines 1-8.
        for (int i = 0; i < 8; ++i) {
            scanner.Feed(lines[i]);
        }
        const std::vector<WorkItem>& items = scanner.Work().Items();
        QCOMPARE(items.size(), 2U);
        QCOMPARE(items[0].Kind, "shell");
        QVERIFY(items[0].Ended);
        QVERIFY(items[0].Failed);
        QCOMPARE(items[0].Outcome, "exit 1");
        QCOMPARE(items[1].Kind, "agent");
        QVERIFY(!items[1].Ended);
        // Its notice with a status and every child tag: it leaves the list.
        scanner.Feed(lines[8]);
        QCOMPARE(items.size(), 1U);
        for (qsizetype i = 9; i < lines.size(); ++i) {
            scanner.Feed(lines[i]);
        }
        // The monitor event and the hand-back of a subagent are no prompts.
        QVERIFY(scanner.Prompts().empty());
        QVERIFY(scanner.TakeWarnings().isEmpty());
    }

    // `/context` leaves records that are no message: the adapter gives
    // nothing for them, and the scan reads the table of the Markdown one.
    void TheRecordsOfContextAreNoMessage() {
        const ChatList list = Parsed("context_real");
        QCOMPARE(list.Items().size(), 3U);
        for (const QJsonObject& item : list.Items()) {
            QVERIFY(!QJsonDocument(item).toJson().contains("Context Usage"));
        }
        QueuedPrompts scanner;
        scanner.Scan(Fixture("claude_acp/context_real.jsonl"));
        QVERIFY(scanner.Prompts().empty());
        QVERIFY(scanner.Waiting().isEmpty());
        QCOMPARE(scanner.Received(), 0);
        QCOMPARE(scanner.Categories().Count, 1);
    }

    void TheTableOfContextIsRead_data() {
        QTest::addColumn<QByteArray>("from");
        QTest::addColumn<QByteArray>("to");
        QTest::addColumn<QString>("rows");
        const QString all =
            "System prompt=2.7k, System tools=7k, MCP server "
            "instructions=239, Memory files=14.4k, Skills=6.7k, "
            "Messages=52.7k";
        const QByteArray window = "83.7k / 200k (42%)";
        QTest::newRow("200k") << window << window << all;
        QTest::newRow("400k")
            << window << QByteArray("44.8k / 400k (11%)") << all;
        QTest::newRow("1m") << window << QByteArray("188.4k / 1m (19%)") << all;
        QTest::newRow("a category that is not known")
            << QByteArray("| Skills |") << QByteArray("| Something new |")
            << QString(all).replace("Skills", "Something new");
        QTest::newRow("another header") << QByteArray("| Category |")
                                        << QByteArray("| Kind |") << QString();
        QTest::newRow("another column")
            << QByteArray("| Percentage |") << QByteArray("| Share | Of |")
            << QString();
        QTest::newRow("another table first")
            << QByteArray("### Estimated")
            << QByteArray(
                   "### Estimated\\n\\nnone\\n\\n"
                   "| Server | Tokens |\\n###")
            << all;
        QTest::newRow("no table")
            << QByteArray("| Category | Tokens | Percentage |")
            << QByteArray("none") << QString();
    }
    void TheTableOfContextIsRead() {
        QFETCH(QByteArray, from);
        QFETCH(QByteArray, to);
        QFETCH(QString, rows);
        QByteArray records = ReadFile(Fixture("claude_acp/context_real.jsonl"));
        QVERIFY(records.contains(from));
        records.replace(from, to);
        QueuedPrompts scanner;
        for (const QByteArray& line : records.split('\n')) {
            scanner.Feed(line);
        }
        QCOMPARE(scanner.Categories().Count, 1);
        QCOMPARE(scanner.Categories().Failed, rows.isEmpty());
        QStringList read;
        for (const auto& row : scanner.Categories().Rows) {
            read.append(row.Name + '=' + row.Tokens);
        }
        QCOMPARE(read.join(", "), rows);
        QCOMPARE(scanner.Categories().At > 0, !rows.isEmpty());
    }

    // A compaction takes the rows; a file that has the heading in the result
    // of a tool (written by hand) is not an answer.
    void ACompactionTakesTheCategories() {
        QueuedPrompts scanner;
        for (const QByteArray& line :
             ReadFile(Fixture("claude_acp/context_real.jsonl")).split('\n')) {
            scanner.Feed(line);
        }
        QVERIFY(!scanner.Categories().Rows.empty());
        scanner.Feed(
            R"({"type":"system","subtype":"compact_boundary","uuid":"c"})");
        QVERIFY(scanner.Categories().Rows.empty());
        QCOMPARE(scanner.Categories().At, 0);
        QCOMPARE(scanner.Categories().Count, 1);
        scanner.Feed(R"({"type":"user","message":{"role":"user","content":[)"
                     R"({"type":"tool_result","tool_use_id":"t",)"
                     R"("content":"## Context Usage"}]}})");
        QCOMPARE(scanner.Categories().Count, 1);
    }

    // Every record type and attachment type of a real session is known.
    void TheKindsOfARealSessionAreNotWarnedAbout() {
        for (const QString& name :
             QDir(Fixture("claude_acp")).entryList({"*.jsonl"}, QDir::Files)) {
            QueuedPrompts scanner;
            scanner.Scan(Fixture("claude_acp/" + name));
            QVERIFY2(scanner.TakeWarnings().isEmpty(), qPrintable(name));
        }
    }

    // Kinds that Claude Code writes in normal work and the chat has nothing to
    // show for are skipped without a word.
    void TheKindsTheChatSkipsAreNotWarnedAbout() {
        QueuedPrompts scanner;
        QList<QByteArray> lines;
        for (const char* type : {"cost-state", "isolation-latch",
                                 "custom-title", "agent-setting"}) {
            lines.append(QByteArray("{\"type\":\"") + type + "\"}");
        }
        for (const char* type :
             {"file", "command_permissions", "critical_system_reminder",
              "invoked_skills", "hook_cancelled", "plan_mode_exit",
              "hook_non_blocking_error", "hook_permission_decision"}) {
            lines.append(QByteArray("{\"parentUuid\":\"p\",\"attachment\":"
                                    "{\"type\":\"") +
                         type + "\"},\"type\":\"attachment\"}");
        }
        FeedAll(scanner, lines);
        QVERIFY(scanner.TakeWarnings().isEmpty());
    }

    // A kind that is not known is told once, with its name and nothing else
    // of the line; a notification status too.
    void AKindThatIsNotKnownIsToldOnceByItsNameOnly() {
        QueuedPrompts scanner;
        const QByteArray secret = "SECRET-CONTENT";
        FeedAll(scanner,
                {"{\"type\":\"new-thing\",\"x\":\"" + secret + "\"}",
                 "{\"type\":\"new-thing\",\"x\":\"" + secret + "\"}",
                 "{\"type\":\"user\",\"x\":\"" + secret + "\"}",
                 "{\"type\":\"odd name " + secret + "\"}",
                 "{\"parentUuid\":\"p\",\"attachment\":{\"type\":\"new_att\","
                 "\"text\":\"" +
                     secret + "\"},\"type\":\"attachment\"}",
                 "{\"parentUuid\":\"p\",\"attachment\":{\"type\":\"new_att\"},"
                 "\"type\":\"attachment\"}",
                 Notice("t", "", "odd-status", "Neutral", 1),
                 Notice("t", "", "odd-status", "Neutral", 2)});
        QCOMPARE(scanner.TakeWarnings(),
                 (QStringList{
                     "transcript record type \"new-thing\" is not known; "
                     "ignored",
                     "transcript record type \"(odd name)\" is not known; "
                     "ignored",
                     "transcript attachment type \"new_att\" is not known; "
                     "ignored",
                     "transcript task-notification status \"odd-status\" is "
                     "not known; ignored"}));
        // Told, not told again.
        FeedAll(scanner, {"{\"type\":\"new-thing\"}"});
        QVERIFY(scanner.TakeWarnings().isEmpty());
    }

    // A file that makes up names does not grow the set or the log: past the
    // bound one line says the rest is not logged.
    void TheKindsToldAreBoundedPerChat() {
        QueuedPrompts scanner;
        for (int i = 0; i < 3 * UnknownKinds::MAX_KINDS; ++i) {
            FeedAll(scanner,
                    {"{\"type\":\"new-" + QByteArray::number(i) + "\"}"});
        }
        const QStringList warnings = scanner.TakeWarnings();
        QCOMPARE(warnings.size(), UnknownKinds::MAX_KINDS + 1);
        QVERIFY(warnings.last().contains("not logged"));
        FeedAll(scanner, {"{\"type\":\"another-one\"}"});
        QVERIFY(scanner.TakeWarnings().isEmpty());
    }

    void AScanReadsOnFromWhereItStoppedAndOnlyWholeLines() {
        const QList<QByteArray> lines =
            ReadFile(Fixture("claude_acp/queued_prompt.jsonl")).split('\n');
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath("t.jsonl");
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QueuedPrompts scanner;
        QVERIFY(scanner.Scan(path).empty());
        // The first prompt, and half of the line after it.
        for (int i = 0; i < 4; ++i) {
            file.write(lines[i] + '\n');
        }
        file.write(lines[4].left(10));
        file.flush();
        QCOMPARE(scanner.Scan(path).size(), 1U);
        // The rest of the file; no line is fed twice.
        file.write(lines[4].mid(10) + '\n');
        for (int i = 5; i < 13; ++i) {
            file.write(lines[i] + '\n');
        }
        file.flush();
        const std::vector<QueuedPrompt>& prompts = scanner.Scan(path);
        QCOMPARE(prompts.size(), 2U);
        QCOMPARE(prompts[0].Keys, (QSet<QString>{"msg-2", "toolu-3"}));
        // A file that is shorter is read from the start.
        QVERIFY(file.resize(0));
        file.seek(0);
        file.write(lines[0] + '\n');
        file.flush();
        QVERIFY(scanner.Scan(path).empty());
    }

    // The adapter gives TodoWrite as a `plan` with no messageId and no
    // toolCallId: it has no key, so it does not end the keys of the prompt.
    void ATodoWriteBeforeTheAnswerDoesNotAnchorAPrompt() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath("t.jsonl");
        WriteAll(
            path,
            QueuedRecord("uuid-q", "P") +
                AssistantRecord("msg-1", QJsonObject{{"type", "tool_use"},
                                                     {"id", "toolu-t"},
                                                     {"name", "TodoWrite"}}) +
                Record({{"type", "user"},
                        {"uuid", "uuid-r"},
                        {"message",
                         QJsonObject{
                             {"content", QJsonArray{QJsonObject{
                                             {"type", "tool_result"},
                                             {"tool_use_id", "toolu-t"}}}}}}}) +
                TextBlock("msg-2", "The answer."));
        QueuedPrompts scanner;
        const std::vector<QueuedPrompt>& prompts = scanner.Scan(path);
        QCOMPARE(prompts.size(), 1U);
        QCOMPARE(prompts[0].Keys, (QSet<QString>{"msg-1", "msg-2"}));
        const QJsonObject plan{
            {"sessionUpdate", "plan"},
            {"entries", QJsonArray{QJsonObject{{"content", "Step"},
                                               {"status", "pending"}}}}};
        const QJsonObject answer = [] {
            QJsonObject update = Chunk("agent_message_chunk", "The answer.");
            update.insert("messageId", "msg-2");
            return update;
        }();
        // A read from the start.
        ChatList start;
        start.SetQueued(prompts);
        start.Apply(plan);
        start.Apply(answer);
        start.FlushQueued();
        // Two reads by a cursor, split at the plan.
        ChatList cursor;
        cursor.SetQueued(prompts);
        cursor.Apply(plan);
        cursor.FlushQueued();
        cursor.SetQueued(prompts);
        cursor.Apply(answer);
        cursor.FlushQueued();
        const QStringList expected{"", "P", "The answer."};
        QCOMPARE(TextsOf(start.Items()), expected);
        QCOMPARE(TextsOf(cursor.Items()), expected);
    }

    // Claude Code writes `source_uuid` on the attachment, and the adapter
    // gives the prompt as `user_message_chunk`s under that id: the scan takes
    // it as the id of the prompt, so the prompt is not shown a second time.
    void AQueuedPromptTheAdapterGivesIsShownOnce() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath("t.jsonl");
        const QJsonObject image{
            {"type", "image"},
            {"source", QJsonObject{{"type", "base64"},
                                   {"media_type", "image/png"},
                                   {"data", RealPicture()}}}};
        WriteAll(
            path,
            Record({{"type", "attachment"},
                    {"uuid", "uuid-q"},
                    {"attachment",
                     QJsonObject{
                         {"type", "queued_command"},
                         {"source_uuid", "source-q"},
                         {"prompt", QJsonArray{QJsonObject{{"type", "text"},
                                                           {"text", "Look."}},
                                               image}},
                         {"commandMode", "prompt"},
                         {"origin", QJsonObject{{"kind", "human"}}}}}}) +
                TextBlock("msg-2", "The answer."));
        QueuedPrompts scanner;
        const std::vector<QueuedPrompt>& prompts = scanner.Scan(path);
        QCOMPARE(prompts.size(), 1U);
        QCOMPARE(prompts[0].Uuid, QString("source-q"));
        ChatList list;
        list.SetQueued(prompts);
        for (const QJsonObject& content :
             {QJsonObject{{"type", "text"}, {"text", "Look."}},
              QJsonObject{{"type", "image"},
                          {"data", RealPicture()},
                          {"mimeType", "image/png"}}}) {
            list.Apply({{"sessionUpdate", "user_message_chunk"},
                        {"content", content},
                        {"messageId", "source-q"}});
        }
        QJsonObject answer = Chunk("agent_message_chunk", "The answer.");
        answer.insert("messageId", "msg-2");
        list.Apply(answer);
        list.FlushQueued();
        QCOMPARE(TextsOf(list.Items()),
                 (QStringList{"Look.", "[image]", "The answer."}));
    }

    // The image of a prompt that Claude Code queued has no "[Image: source:]"
    // after it: the file that roost wrote for the send is found by its bytes.
    // `files` are written into the directory of the pictures first.
    static QString PathOfQueuedImage(const QMap<QString, QByteArray>& files,
                                     const QByteArray& sent) {
        QTemporaryDir directory;
        if (!directory.isValid()) {
            return "no directory";
        }
        for (auto it = files.begin(); it != files.end(); ++it) {
            WriteAll(directory.filePath(it.key()), it.value());
        }
        ChatList list;
        list.Apply(
            {{"sessionUpdate", "user_message_chunk"},
             {"content",
              QJsonObject{{"type", "image"},
                          {"data", QString::fromLatin1(sent.toBase64())}}},
             {"messageId", "source-q"}});
        list.ResolvePictures(directory.path());
        const QJsonObject item = list.Items().front();
        return item.value("imagePath")
            .toString()
            .replace(directory.path(), "<dir>");
    }

    void AnImageOfAQueuedPromptShowsTheFileOfTheSend() {
        QCOMPARE(
            PathOfQueuedImage({{"a.png", "PNGDATA1"}, {"b.png", "OTHER!!!"}},
                              "PNGDATA1"),
            QString("<dir>/a.png"));
    }

    // The data of an image that no file has is written as `<uuid>.png`: the
    // feed gets a path for every picture that came with data.
    void AnImageWithNoFileIsWrittenToAFile() {
        const QString path = PathOfQueuedImage({}, "PNGDATA1");
        static const QRegularExpression NAME(
            R"(\A<dir>/[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}\.png\z)");
        QVERIFY2(NAME.match(path).hasMatch(), qPrintable(path));
    }

    void AFileOfTheSameSizeButOtherBytesIsNoMatch() {
        const QString path =
            PathOfQueuedImage({{"a.png", "PNGDATA2"}}, "PNGDATA1");
        QVERIFY(!path.isEmpty());
        QVERIFY(!path.endsWith("/a.png"));
    }

    // user_blocks: an image block with its data and no source line, as Claude
    // Code writes a picture pasted in its terminal. It gets a file with the
    // bytes of the block, owner only.
    void AnImageWithNoSourceGetsAFileOfItsData() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        ChatList list = Parsed("user_blocks");
        QVERIFY(!list.Items()[1].contains("imagePath"));
        list.ResolvePictures(directory.path() + "/session");
        const QString path = list.Items()[1].value("imagePath").toString();
        QVERIFY(path.startsWith(directory.path() + "/session/"));
        QCOMPARE(ReadFile(path), QByteArray::fromBase64("iVBORw0KGgo="));
        QVERIFY(!(QFile::permissions(path) &
                  (QFileDevice::ReadGroup | QFileDevice::ReadOther |
                   QFileDevice::WriteGroup | QFileDevice::WriteOther)));
        // The same bytes the next time: the same file, nothing new.
        ChatList again = Parsed("user_blocks");
        again.ResolvePictures(directory.path() + "/session");
        QCOMPARE(again.Items()[1].value("imagePath").toString(), path);
        QCOMPARE(again.PictureHashCount(), 0);
        QCOMPARE(
            QDir(directory.path() + "/session").entryList(QDir::Files).size(),
            1);
    }

    // queued_real: the text of the prompt has the `[Image #1]` mark of the
    // terminal and the image follows it; with the picture shown the mark goes,
    // without it (no directory to write to) the mark stays.
    void TheMarkOfAPictureGoesWhenThePictureHasAPath() {
        QueuedPrompts scanner;
        const auto prompts =
            scanner.Scan(Fixture("claude_acp/queued_real.jsonl"));
        const auto build = [&prompts]() {
            auto list = std::make_unique<ChatList>();
            list->SetQueued(prompts);
            list->FlushQueued();
            return list;
        };
        const auto before = build();
        QVERIFY(
            before->Items()[1].value("text").toString().contains("[Image #1]"));
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto list = build();
        list->ResolvePictures(directory.path());
        QCOMPARE(list->Items()[1].value("text").toString(),
                 "Queued with a picture and <pasted_content "
                 "id=\"paste-1\">Neutral pasted text.</pasted_content "
                 "id=\"paste-1\">");
        QVERIFY(list->Items()[2].contains("imagePath"));
    }

    // The record of a picture pasted in the terminal and a text typed, as
    // Claude Code writes it (typed_image_real): no source line, the text has
    // the mark. The picture gets a file with its bytes, 0600, and the mark
    // goes from the text. A reread (a list with no hashes) takes the same file
    // by its name and size: it lists and hashes nothing.
    void ATypedPictureOfARealRecordIsShownAndLosesItsMark() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString pictures = directory.path() + "/session";
        ChatList list = Parsed("typed_image_real");
        QCOMPARE(list.Items()[0].value("text").toString(),
                 "[Image #1] Look at this");
        QVERIFY(!list.Items()[1].contains("imagePath"));
        list.ResolvePictures(pictures);
        QCOMPARE(list.Items()[0].value("text").toString(), "Look at this");
        const QString path = list.Items()[1].value("imagePath").toString();
        QVERIFY(path.startsWith(pictures + "/"));
        QVERIFY(path.endsWith(".png"));
        QCOMPARE(ReadFile(path),
                 QByteArray::fromBase64(RealPicture().toLatin1()));
        QVERIFY(!(QFile::permissions(path) &
                  (QFileDevice::ReadGroup | QFileDevice::ReadOther |
                   QFileDevice::WriteGroup | QFileDevice::WriteOther)));
        ChatList again = Parsed("typed_image_real");
        again.ResolvePictures(pictures);
        QCOMPARE(again.Items()[1].value("imagePath").toString(), path);
        QCOMPARE(again.Items()[0].value("text").toString(), "Look at this");
        QCOMPARE(again.PictureHashCount(), 0);
        QCOMPARE(QDir(pictures).entryList(QDir::Files).size(), 1);
    }

    // A file that a crash cut short is not taken for the picture: the size is
    // what it is told by, and the file is replaced whole.
    void ATornFileOfThePictureIsWrittenAgain() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        ChatList first = Parsed("typed_image_real");
        first.ResolvePictures(directory.path());
        const QString path = first.Items()[1].value("imagePath").toString();
        QFile torn(path);
        QVERIFY(torn.resize(5));
        ChatList list = Parsed("typed_image_real");
        list.ResolvePictures(directory.path());
        QCOMPARE(list.Items()[1].value("imagePath").toString(), path);
        QCOMPARE(ReadFile(path),
                 QByteArray::fromBase64(RealPicture().toLatin1()));
        // Nothing is left of the write beside the file.
        QCOMPARE(QDir(directory.path()).entryList(QDir::Files).size(), 1);
    }

    // The file is named for the media type of the picture.
    void TheExtensionOfThePictureFileIsOfItsMediaType() {
        const QMap<QString, QString> expected{{"image/png", ".png"},
                                              {"image/jpeg", ".jpg"},
                                              {"image/gif", ".gif"},
                                              {"image/webp", ".webp"}};
        for (auto it = expected.begin(); it != expected.end(); ++it) {
            QTemporaryDir directory;
            QVERIFY(directory.isValid());
            ChatList list;
            // shortcut: the bytes are the real png whatever the type says; no
            // real record of a jpeg, gif or webp paste is at hand.
            list.Apply({{"sessionUpdate", "user_message_chunk"},
                        {"content", QJsonObject{{"type", "image"},
                                                {"data", RealPicture()},
                                                {"mimeType", it.key()}}},
                        {"messageId", "m"}});
            list.ResolvePictures(directory.path());
            QVERIFY2(list.Items()[0]
                         .value("imagePath")
                         .toString()
                         .endsWith(it.value()),
                     qPrintable(it.key()));
        }
    }

    // The marks of a message are cut one for each picture of it that has a
    // path, and the text the person typed stays, a string that looks like a
    // mark too.
    void OnlyTheMarksOfThePicturesGo() {
        const auto picture = [](const QString& data) {
            return QJsonObject{
                {"sessionUpdate", "user_message_chunk"},
                {"content", QJsonObject{{"type", "image"},
                                        {"data", data},
                                        {"mimeType", "image/png"}}},
                {"messageId", "m"}};
        };
        const auto text = [](const QString& words) {
            return QJsonObject{
                {"sessionUpdate", "user_message_chunk"},
                {"content", QJsonObject{{"type", "text"}, {"text", words}}},
                {"messageId", "m"}};
        };
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        {
            // One picture: the first mark goes, the one the person typed after
            // it stays.
            ChatList list;
            list.Apply(text("[Image #1] see [Image #3] too"));
            list.Apply(picture(RealPicture()));
            list.ResolvePictures(directory.path());
            QCOMPARE(list.Items()[0].value("text").toString(),
                     "see [Image #3] too");
        }
        {
            // Two pictures, the first with no data (no path): its mark stays,
            // the mark of the second goes.
            ChatList list;
            list.Apply(text("[Image #1] [Image #2] both"));
            list.Apply(picture(QString()));
            list.Apply(picture(RealPicture()));
            list.ResolvePictures(directory.path());
            QVERIFY(!list.Items()[1].contains("imagePath"));
            QVERIFY(list.Items()[2].contains("imagePath"));
            QCOMPARE(list.Items()[0].value("text").toString(),
                     "[Image #1] both");
        }
        {
            // A text of another message is not touched.
            ChatList list;
            QJsonObject other = text("[Image #1] mine");
            other.insert("messageId", "n");
            list.Apply(other);
            list.Apply(picture(RealPicture()));
            list.ResolvePictures(directory.path());
            QCOMPARE(list.Items()[0].value("text").toString(),
                     "[Image #1] mine");
        }
    }

    // An image that no file matches costs one hash of each file, not one per
    // read; a new image or a new file is looked at again.
    void AnImageThatNeverMatchesHashesEachFileOnce() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        WriteAll(directory.filePath("a.png"), "OTHER!!!");
        ChatList list;
        const auto sendImage = [&list](const QByteArray& bytes) {
            list.Apply(
                {{"sessionUpdate", "user_message_chunk"},
                 {"content",
                  QJsonObject{{"type", "image"},
                              {"data", QString::fromLatin1(bytes.toBase64())}}},
                 {"messageId", "source-q"}});
        };
        sendImage("PNGDATA1");
        list.ResolvePictures(directory.path());
        QCOMPARE(list.PictureHashCount(), 1);
        list.ResolvePictures(directory.path());
        list.ResolvePictures(directory.path());
        QCOMPARE(list.PictureHashCount(), 1);
        // The picture of no file is written, and so is found: no new image
        // waits, nothing is listed or hashed.
        QVERIFY(list.Items().front().contains("imagePath"));
        QCOMPARE(list.PictureHashCount(), 1);
    }

    // A prompt with a picture keeps the data of it up to the size of a picture
    // (the feed writes it to a file); with none it is shown as `[image]`.
    void AnImageOfAQueuedPromptKeepsItsData() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath("t.jsonl");
        WriteAll(path,
                 QueuedRecord(
                     "uuid-q",
                     QJsonArray{
                         QJsonObject{{"type", "text"}, {"text", "Look."}},
                         QJsonObject{{"type", "image"},
                                     {"source",
                                      QJsonObject{{"type", "base64"},
                                                  {"media_type", "image/png"},
                                                  {"data", RealPicture()}}}}}));
        QueuedPrompts scanner;
        const std::vector<QueuedPrompt>& prompts = scanner.Scan(path);
        QCOMPARE(prompts.size(), 1U);
        QCOMPARE(prompts[0].Blocks.size(), 2);
        const QJsonObject image = prompts[0].Blocks[1].toObject();
        QCOMPARE(image, (QJsonObject{{"type", "image"},
                                     {"data", RealPicture()},
                                     {"mimeType", "image/png"}}));
        ChatList list;
        list.SetQueued(prompts);
        list.FlushQueued();
        QCOMPARE(TextsOf(list.Items()), (QStringList{"Look.", "[image]"}));
    }

    void ALineOverTheLimitIsSkippedByAScan() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath("t.jsonl");
        // The giant one is a prompt too: it is skipped, not parsed.
        WriteAll(path,
                 QueuedRecord("uuid-1", "First") +
                     QueuedRecord("uuid-giant", QString(MAX_LINE_LENGTH, 'x')) +
                     QueuedRecord("uuid-2", "Second"));
        QueuedPrompts scanner;
        const std::vector<QueuedPrompt>& prompts = scanner.Scan(path);
        QCOMPARE(prompts.size(), 2U);
        QCOMPARE(prompts[0].Uuid, "src-uuid-1");
        QCOMPARE(prompts[1].Uuid, "src-uuid-2");
        // The offset is past the giant line: the next scan feeds nothing twice.
        QCOMPARE(scanner.Scan(path).size(), 2U);
    }

    // The model of the last assistant message of the session and the last
    // `permission-mode` record, as Claude Code writes them (a subagent's
    // message, a synthetic one and a `model` key inside a tool input are not
    // the session's model).
    void TheModelAndTheModeOfATranscriptAreTheLastOnes() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath("t.jsonl");
        const auto assistant = [](const QString& model, const QString& extra) {
            return QStringLiteral(
                       "{\"parentUuid\":null,\"isSidechain\":%2,\"message\":{"
                       "\"model\":\"%1\",\"id\":\"msg\",\"role\":\"assistant\","
                       "\"content\":[{\"type\":\"tool_use\",\"id\":\"t\","
                       "\"name\":"
                       "\"Agent\",\"input\":{\"model\":\"haiku\"}}]},\"type\":"
                       "\"assistant\"}\n")
                .arg(model, extra)
                .toUtf8();
        };
        const auto mode = [](const QString& name) {
            return QStringLiteral(
                       "{\"type\":\"permission-mode\",\"permissionMode\":\"%"
                       "1\","
                       "\"sessionId\":\"s\"}\n")
                .arg(name)
                .toUtf8();
        };
        WriteAll(path, mode("acceptEdits") +
                           assistant("claude-opus-5-5", "false") +
                           assistant("claude-haiku-5-5", "true") +
                           assistant("<synthetic>", "false"));
        QueuedPrompts scanner;
        scanner.Scan(path);
        QCOMPARE(scanner.Model(), "claude-opus-5-5");
        QCOMPARE(scanner.Mode(), "acceptEdits");
        // The session switches: the later ones are shown, scanned from where
        // the last scan stopped.
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Append));
        file.write(assistant("claude-sonnet-5-5", "false") + mode("plan"));
        file.close();
        scanner.Scan(path);
        QCOMPARE(scanner.Model(), "claude-sonnet-5-5");
        QCOMPARE(scanner.Mode(), "plan");
        // A file with neither has neither.
        WriteAll(directory.filePath("empty.jsonl"), "{}\n");
        scanner.Scan(directory.filePath("empty.jsonl"));
        QVERIFY(scanner.Model().isEmpty() && scanner.Mode().isEmpty());
    }

    // More than 200k tokens in one turn make the window wide for good: a
    // later, smaller turn after `/compact` does not narrow it.
    void TheWideWindowIsKeptOnceSeen() {
        const auto assistant = [](int cacheRead) {
            return QStringLiteral(
                       "{\"type\":\"assistant\",\"message\":{\"model\":"
                       "\"claude-opus-5-5\",\"usage\":{\"input_tokens\":1,"
                       "\"cache_creation_input_tokens\":0,"
                       "\"cache_read_input_tokens\":%1,\"output_tokens\":1}}}")
                .arg(cacheRead)
                .toUtf8();
        };
        QueuedPrompts scanner;
        scanner.Feed(assistant(150000));
        QVERIFY(!scanner.WideWindow());
        scanner.Feed(assistant(342000));
        QVERIFY(scanner.WideWindow());
        scanner.Feed(assistant(20000));
        QVERIFY(scanner.WideWindow());
    }

    // Some sessions have no `permission-mode` record: the mode is on the
    // `user` records; the last of the two kinds wins, and a `permissionMode`
    // in the escaped text of a tool result is nothing.
    void TheModeIsTheLastOfTheUserAndTheModeRecords() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath("t.jsonl");
        const auto user = [](const QString& mode, const QString& text) {
            return QStringLiteral(
                       "{\"parentUuid\":null,\"isSidechain\":false,\"type\":"
                       "\"user\",\"message\":{\"role\":\"user\",\"content\":"
                       "\"%2\"},\"permissionMode\":\"%1\"}\n")
                .arg(mode, text)
                .toUtf8();
        };
        const auto record = [](const QString& name) {
            return QStringLiteral(
                       "{\"type\":\"permission-mode\",\"permissionMode\":\"%"
                       "1\","
                       "\"sessionId\":\"s\"}\n")
                .arg(name)
                .toUtf8();
        };
        // Only `user` records.
        WriteAll(path, user("plan", "a") + user("auto", "b"));
        QueuedPrompts first;
        first.Scan(path);
        QCOMPARE(first.Mode(), "auto");
        // A scanner per file: a rewritten file would continue from the offset.
        // A `permission-mode` record after a `user` one wins ...
        WriteAll(path, user("auto", "a") + record("acceptEdits"));
        QueuedPrompts second;
        second.Scan(path);
        QCOMPARE(second.Mode(), "acceptEdits");
        // ... and a `user` one after the record wins.
        WriteAll(path, record("acceptEdits") + user("plan", "a"));
        QueuedPrompts third;
        third.Scan(path);
        QCOMPARE(third.Mode(), "plan");
        // An escaped record inside the text is not a record.
        WriteAll(path, user("plan",
                            "{\\\"type\\\":\\\"user\\\",\\\"permissionMode\\\":"
                            "\\\"bypassPermissions\\\"}"));
        QueuedPrompts fourth;
        fourth.Scan(path);
        QCOMPARE(fourth.Mode(), "plan");
    }

    // A foreground and a background subagent, two background shells (one that
    // exits with an error, one stopped with `TaskStop`) and a monitor are the
    // work of the session while they have not ended; each ends where the
    // transcript ends it, and a finished shell or monitor leaves after a while.
    void TheBackgroundWorkIsWhatHasNotEnded() {
        const qint64 t0 = 1'800'000'000'000;
        QueuedPrompts scanner;
        FeedAll(
            scanner,
            {Use("Agent", "fg",
                 {{"description", "Review the diff"},
                  {"subagent_type", "reviewer"}},
                 t0),
             Use("Agent", "bg",
                 {{"description", "Write the tests"},
                  {"run_in_background", true}},
                 t0 + 1000),
             Result("bg", {{"isAsync", true}, {"agentId", "agent-bg"}},
                    t0 + 1100),
             Use("Bash", "sh",
                 {{"command", "make all"},
                  {"description", "Build everything"},
                  {"run_in_background", true}},
                 t0 + 2000),
             Result("sh", {{"backgroundTaskId", "task-sh"}}, t0 + 2100),
             Use("Monitor", "mon",
                 {{"description", "CI of the PR"},
                  {"command", "gh pr checks --watch"}},
                 t0 + 3000),
             Result("mon", {{"taskId", "task-mon"}}, t0 + 3100),
             Use("Bash", "sh2",
                 {{"command", "sleep 600"}, {"run_in_background", true}},
                 t0 + 4000),
             Result("sh2", {{"backgroundTaskId", "task-sh2"}}, t0 + 4100),
             // A foreground command and a call of a subagent are no work.
             Use("Bash", "plain", {{"command", "ls"}}, t0 + 4200),
             Use("Agent", "inner", {{"description", "of a subagent"}},
                 t0 + 4300, true),
             Use("TaskStop", "stop", {{"task_id", "task-sh2"}}, t0 + 5000)});
        // The stop has no result yet.
        QCOMPARE(Work(scanner, t0 + 6000),
                 (QStringList{"agent:fg", "agent:bg", "shell:sh", "monitor:mon",
                              "shell:sh2"}));
        const QJsonObject fg = WorkOf(scanner, t0 + 6000, "fg");
        QCOMPARE(fg.value("title").toString(), "Review the diff");
        QCOMPARE(fg.value("type").toString(), "reviewer");
        QVERIFY(!fg.value("background").toBool());
        QCOMPARE(fg.value("startedAt").toDouble(), double(t0));
        QVERIFY(WorkOf(scanner, t0, "bg").value("background").toBool());
        // The description is the title, else the command.
        QCOMPARE(WorkOf(scanner, t0, "sh").value("title").toString(),
                 "Build everything");
        QCOMPARE(WorkOf(scanner, t0, "sh2").value("title").toString(),
                 "sleep 600");

        FeedAll(scanner,
                {Result("stop", {{"message", "Successfully stopped task"}},
                        t0 + 7000),
                 // The foreground subagent ends with its result.
                 Result("fg", {{"agentId", "agent-fg"}}, t0 + 8000)});
        QCOMPARE(
            Work(scanner, t0 + 9000),
            (QStringList{"agent:bg", "shell:sh", "monitor:mon", "shell:sh2*"}));
        const QJsonObject stopped = WorkOf(scanner, t0 + 9000, "sh2");
        QCOMPARE(stopped.value("outcome").toString(), "stopped");
        QVERIFY(!stopped.value("failed").toBool());

        FeedAll(
            scanner,
            {// An event of the monitor does not end it.
             Notice("task-mon", "", "", "Monitor event: \"CI of the PR\"",
                    t0 + 10000, "check 1 passed"),
             // The shell exits with an error; the notification is also
             // written as an attachment, which changes nothing.
             Notice("task-sh", "sh", "failed",
                    "Background command \"make all\" failed with exit code 2",
                    t0 + 11000),
             QueuedNotice(
                 "task-sh", "sh", "failed",
                 "Background command \"make all\" failed with exit code 2",
                 t0 + 11000),
             // The subagent has finished its turn but waits for its own
             // background work: it runs.
             Notice("agent-bg", "bg", "completed",
                    "Agent \"Write the tests\" is waiting on its own "
                    "background work",
                    t0 + 12000)});
        QCOMPARE(Work(scanner, t0 + 13000),
                 (QStringList{"agent:bg", "shell:sh*", "monitor:mon",
                              "shell:sh2*"}));
        const QJsonObject failed = WorkOf(scanner, t0 + 13000, "sh");
        QCOMPARE(failed.value("outcome").toString(), "exit 2");
        QVERIFY(failed.value("failed").toBool());
        QCOMPARE(failed.value("endedAt").toDouble(), double(t0 + 11000));

        // A notification of a task that is not known by its call id is found
        // by the task id.
        FeedAll(scanner,
                {Notice("agent-bg", "", "completed",
                        "Agent \"Write the tests\" finished", t0 + 14000),
                 Notice("task-mon", "", "completed",
                        "Monitor \"CI of the PR\" stream ended", t0 + 15000)});
        QCOMPARE(Work(scanner, t0 + 16000),
                 (QStringList{"shell:sh*", "monitor:mon*", "shell:sh2*"}));
        QCOMPARE(WorkOf(scanner, t0 + 16000, "mon").value("outcome").toString(),
                 "ended");
        // A finished shell or monitor stays for 30 s after its end.
        QCOMPARE(Work(scanner, t0 + 11000 + 30'000),
                 (QStringList{"shell:sh*", "monitor:mon*"}));
        QCOMPARE(Work(scanner, t0 + 15000 + 30'001), (QStringList{}));
    }

    // A subagent that handed its report back with SubagentHandback is done,
    // although the notice says that it waits for its own background work.
    void ASubagentThatHandedBackItsReportEnds() {
        const qint64 t0 = 1'800'000'000'000;
        QueuedPrompts scanner;
        FeedAll(
            scanner,
            {Use("Agent", "bg",
                 {{"description", "Fix it"}, {"run_in_background", true}}, t0),
             Result("bg", {{"isAsync", true}, {"agentId", "agent-bg"}},
                    t0 + 100)});
        QCOMPARE(Work(scanner, t0 + 200), (QStringList{"agent:bg"}));
        FeedAll(
            scanner,
            {Notice("agent-bg", "bg", "completed",
                    "Agent \"Fix it\" is waiting on its own background work",
                    t0 + 300, {},
                    "This agent's report was delivered to you as a "
                    "message from \"agent-bg\" (its SubagentHandback "
                    "call). Read it there.")});
        QCOMPARE(Work(scanner, t0 + 400), (QStringList{}));
    }

    // A call that did not start anything (its result is an error) is not work;
    // the notice of a monitor's expiry ends it, the other notices of it do not.
    void ACallThatFailedAndAMonitorThatExpired() {
        const qint64 t0 = 1'800'000'000'000;
        QueuedPrompts scanner;
        FeedAll(scanner,
                {Use("Bash", "bad",
                     {{"command", "x"}, {"run_in_background", true}}, t0),
                 Result("bad", {}, t0 + 100, true),
                 Use("Monitor", "mon", {{"description", "watch"}}, t0 + 200),
                 Result("mon", {{"taskId", "task-mon"}}, t0 + 300)});
        QCOMPARE(Work(scanner, t0 + 400), (QStringList{"monitor:mon"}));
        FeedAll(
            scanner,
            {Notice("task-mon", "", "", "Monitor event: \"watch\"", t0 + 500,
                    "[Monitor expired after 30m with no events delivered.]")});
        QCOMPARE(Work(scanner, t0 + 600), (QStringList{"monitor:mon*"}));
        QCOMPARE(WorkOf(scanner, t0 + 600, "mon").value("outcome").toString(),
                 "expired");
    }

    // The last step of a subagent is the last tool call in its own transcript,
    // `<session>/subagents/agent-<id>.jsonl`, which its `.meta.json` ties to
    // the call that started it; it follows the file at each scan.
    void TheLastStepOfASubagentIsFromItsOwnTranscript() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const qint64 t0 = 1'800'000'000'000;
        const QString path = directory.filePath("sess.jsonl");
        WriteAll(
            path,
            Use("Agent", "fg", {{"description", "Look around"}}, t0) + "\n");
        QVERIFY(QDir(directory.path()).mkpath("sess/subagents"));
        WriteAll(directory.filePath("sess/subagents/agent-a1.meta.json"),
                 R"({"agentType":"general-purpose","toolUseId":"fg"})");
        const auto step = [](const QString& tool, const QJsonObject& input) {
            return Use(tool, "x", input, 0, true) + "\n";
        };
        const QString own = directory.filePath("sess/subagents/agent-a1.jsonl");
        WriteAll(own, step("Read", {{"file_path", "/src/main.cpp"}}));
        QueuedPrompts scanner;
        scanner.Scan(path);
        // The scan does not look: the steps are refreshed once per read, by
        // the one who reads.
        QVERIFY(!WorkOf(scanner, t0, "fg").contains("step"));
        scanner.Work().RefreshSteps(path);
        QCOMPARE(WorkOf(scanner, t0, "fg").value("step").toString(),
                 "Read /src/main.cpp");
        // Another step: seen at the next scan, though `path` did not change.
        QFile file(own);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Append));
        file.write(step("Grep", {{"pattern", "TODO"}, {"path", "/src"}}));
        file.close();
        scanner.Scan(path);
        scanner.Work().RefreshSteps(path);
        QCOMPARE(WorkOf(scanner, t0, "fg").value("step").toString(),
                 "Grep TODO");
        // A subagent with no transcript yet has no step.
        QFile::remove(own);
        QueuedPrompts other;
        other.Scan(path);
        other.Work().RefreshSteps(path);
        QVERIFY(!WorkOf(other, t0, "fg").contains("step"));
    }

    // A subagent with no meta is looked for again only when the directory
    // changes, not at every refresh.
    void ASubagentWithoutAMetaIsNotSoughtAtEveryRefresh() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const qint64 t0 = 1'800'000'000'000;
        const QString path = directory.filePath("sess.jsonl");
        const QString subagents = directory.filePath("sess/subagents");
        QVERIFY(QDir(directory.path()).mkpath("sess/subagents"));
        QueuedPrompts scanner;
        FeedAll(scanner, {Use("Agent", "fg", {{"description", "L"}}, t0)});
        scanner.Work().RefreshSteps(path);
        const QDateTime before = QFileInfo(subagents).lastModified();
        WriteAll(directory.filePath("sess/subagents/agent-a1.meta.json"),
                 R"({"toolUseId":"fg"})");
        WriteAll(directory.filePath("sess/subagents/agent-a1.jsonl"),
                 Use("Read", "x", {{"file_path", "/a"}}, 0, true) + "\n");
        // The directory looks as it did at the miss: no new look.
        const auto setTime = [&](const QDateTime& time) {
            const qint64 ms = time.toMSecsSinceEpoch();
            const timespec at{static_cast<time_t>(ms / 1000),
                              static_cast<long>(ms % 1000) * 1'000'000};
            const timespec both[2] = {at, at};
            QVERIFY(utimensat(AT_FDCWD, subagents.toUtf8().constData(), both,
                              0) == 0);
        };
        setTime(before);
        scanner.Work().RefreshSteps(path);
        QVERIFY(!WorkOf(scanner, t0, "fg").contains("step"));
        setTime(before.addSecs(5));
        scanner.Work().RefreshSteps(path);
        QCOMPARE(WorkOf(scanner, t0, "fg").value("step").toString(), "Read /a");
    }

    // A request blob repeats the calls that were sent before, after their
    // results: it starts nothing.
    void ARequestBlobStartsNothing() {
        const qint64 t0 = 1'800'000'000'000;
        QueuedPrompts scanner;
        const QJsonObject input{{"description", "Build"},
                                {"command", "make"},
                                {"run_in_background", true}};
        FeedAll(scanner,
                {Use("Bash", "sh", input, t0),
                 Result("sh", {{"backgroundTaskId", "task-sh"}}, t0 + 100),
                 Blob("Bash", "sh", input),
                 Notice("task-sh", "sh", "completed", "done", t0 + 200)});
        QCOMPARE(Work(scanner, t0 + 300), (QStringList{"shell:sh*"}));
        QCOMPARE(scanner.Work().Items().size(), size_t(1));
    }

    // Whether a call runs in the background is told by its result: a subagent
    // that Claude Code sent to the background, a command moved there by Ctrl+B;
    // a command that stays in the foreground is not work.
    void TheResultDecidesWhetherACallIsInTheBackground() {
        const qint64 t0 = 1'800'000'000'000;
        QueuedPrompts scanner;
        FeedAll(
            scanner,
            {Use("Agent", "ag", {{"description", "Look"}}, t0),
             Result("ag", {{"status", "async_launched"}, {"agentId", "a1"}},
                    t0 + 100),
             Use("Bash", "moved", {{"command", "sleep 600"}}, t0 + 200),
             Result("moved", {{"backgroundTaskId", "task-moved"}}, t0 + 300),
             Use("Bash", "plain", {{"command", "ls"}}, t0 + 400),
             Result("plain", {{"stdout", "x"}}, t0 + 500),
             Use("Bash", "running", {{"command", "make"}}, t0 + 600)});
        // `running` has no result yet: a command of the turn.
        QCOMPARE(Work(scanner, t0 + 700),
                 (QStringList{"agent:ag", "shell:moved"}));
        QVERIFY(WorkOf(scanner, t0 + 700, "ag").value("background").toBool());
        QVERIFY(
            WorkOf(scanner, t0 + 700, "moved").value("background").toBool());
        // Their notifications end them, by the call id or the task id.
        FeedAll(scanner, {Notice("a1", "ag", "completed",
                                 "Agent \"Look\" finished", t0 + 800),
                          Notice("task-moved", "", "completed", "exit code 0",
                                 t0 + 900)});
        QCOMPARE(Work(scanner, t0 + 1000), (QStringList{"shell:moved*"}));
    }

    // A process that is not the one that wrote the work sends no notification
    // for it: what began before the `session_context` of a new process is
    // gone. A compaction writes one too, right after its `compact_boundary`,
    // in the same process.
    void ANewProcessDropsTheWorkOfTheOldOne() {
        const qint64 t0 = 1'800'000'000'000;
        QueuedPrompts scanner;
        const auto sleep = [&](const QString& id, qint64 at) {
            return QList<QByteArray>{
                Use("Bash", id,
                    {{"command", "sleep 600"}, {"run_in_background", true}},
                    at),
                Result(id, {{"backgroundTaskId", "task-" + id}}, at + 1)};
        };
        FeedAll(scanner, {Context(t0)});
        FeedAll(scanner, sleep("a", t0 + 10));
        FeedAll(scanner, {Boundary(t0 + 20), Context(t0 + 21)});
        QCOMPARE(Work(scanner, t0 + 30), (QStringList{"shell:a"}));
        FeedAll(scanner, {Context(t0 + 1000)});
        QCOMPARE(Work(scanner, t0 + 1001), (QStringList{}));
        FeedAll(scanner, sleep("b", t0 + 1010));
        QCOMPARE(Work(scanner, t0 + 1020), (QStringList{"shell:b"}));
    }

    // Subagents may outlive the process that started them (an update restarts
    // it): one stays while its own file was written after the new process
    // began, and goes when it was not.
    void ASubagentOfTheOldProcessLivesWhileItsFileIsWritten() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const qint64 t0 = 1'800'000'000'000;
        const QString path = directory.filePath("sess.jsonl");
        QVERIFY(QDir(directory.path()).mkpath("sess/subagents"));
        for (const QString id : {"alive", "dead"}) {
            WriteAll(
                directory.filePath("sess/subagents/agent-" + id + ".meta.json"),
                "{\"toolUseId\":\"" + id.toUtf8() + "\"}");
            WriteAll(
                directory.filePath("sess/subagents/agent-" + id + ".jsonl"),
                "\n");
            QFile file(
                directory.filePath("sess/subagents/agent-" + id + ".jsonl"));
            QVERIFY(file.open(QIODevice::ReadWrite));
            QVERIFY(file.setFileTime(QDateTime::fromMSecsSinceEpoch(
                                         id == "alive" ? t0 + 2000 : t0 + 500),
                                     QFileDevice::FileModificationTime));
        }
        QueuedPrompts scanner;
        FeedAll(
            scanner,
            {Context(t0),
             Use("Agent", "alive", {{"description", "A"}}, t0 + 10),
             Result("alive", {{"status", "async_launched"}, {"agentId", "a1"}},
                    t0 + 11),
             Use("Agent", "dead", {{"description", "D"}}, t0 + 12),
             Result("dead", {{"status", "async_launched"}, {"agentId", "a2"}},
                    t0 + 13),
             Context(t0 + 1000)});
        scanner.Work().RefreshSteps(
            path, t0 + 1000 + BackgroundWork::UNVERIFIED_GRACE_MS + 1);
        QCOMPARE(Work(scanner, t0 + 1001), (QStringList{"agent:alive"}));
    }

    // A subagent of the old process that is silent (inside a long call) stays
    // for the grace period, and goes on a later poll without a new line.
    void ASilentSubagentStaysForTheGracePeriodThenGoes() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const qint64 t0 = 1'800'000'000'000;
        const qint64 grace = BackgroundWork::UNVERIFIED_GRACE_MS;
        const QString path = directory.filePath("sess.jsonl");
        QVERIFY(QDir(directory.path()).mkpath("sess/subagents"));
        const QString file = directory.filePath("sess/subagents/agent-s.jsonl");
        WriteAll(directory.filePath("sess/subagents/agent-s.meta.json"),
                 "{\"toolUseId\":\"s\"}");
        WriteAll(file, "\n");
        QFile written(file);
        QVERIFY(written.open(QIODevice::ReadWrite));
        QVERIFY(written.setFileTime(QDateTime::fromMSecsSinceEpoch(t0 + 500),
                                    QFileDevice::FileModificationTime));
        QueuedPrompts scanner;
        FeedAll(
            scanner,
            {Context(t0), Use("Agent", "s", {{"description", "S"}}, t0 + 10),
             Result("s", {{"status", "async_launched"}, {"agentId", "a1"}},
                    t0 + 11),
             Context(t0 + 1000)});
        // Within the grace period.
        scanner.Work().RefreshSteps(path, t0 + 1000 + grace);
        QCOMPARE(Work(scanner, t0 + 1001), (QStringList{"agent:s"}));
        // Past it, still no write.
        scanner.Work().RefreshSteps(path, t0 + 1000 + grace + 1);
        QCOMPARE(Work(scanner, t0 + 1001), (QStringList{}));
    }

    // A write after the record verifies the subagent for good.
    void ASubagentWrittenAfterTheRecordIsVerified() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const qint64 t0 = 1'800'000'000'000;
        const qint64 grace = BackgroundWork::UNVERIFIED_GRACE_MS;
        const QString path = directory.filePath("sess.jsonl");
        QVERIFY(QDir(directory.path()).mkpath("sess/subagents"));
        const QString file = directory.filePath("sess/subagents/agent-s.jsonl");
        WriteAll(directory.filePath("sess/subagents/agent-s.meta.json"),
                 "{\"toolUseId\":\"s\"}");
        WriteAll(file, "\n");
        QFile written(file);
        QVERIFY(written.open(QIODevice::ReadWrite));
        QVERIFY(written.setFileTime(QDateTime::fromMSecsSinceEpoch(t0 + 500),
                                    QFileDevice::FileModificationTime));
        QueuedPrompts scanner;
        FeedAll(
            scanner,
            {Context(t0), Use("Agent", "s", {{"description", "S"}}, t0 + 10),
             Result("s", {{"status", "async_launched"}, {"agentId", "a1"}},
                    t0 + 11),
             Context(t0 + 1000)});
        QVERIFY(written.setFileTime(QDateTime::fromMSecsSinceEpoch(t0 + 2000),
                                    QFileDevice::FileModificationTime));
        scanner.Work().RefreshSteps(path, t0 + 2000);
        // Silent again for longer than the grace period: a live agent now.
        scanner.Work().RefreshSteps(path, t0 + 2000 + 2 * grace);
        QCOMPARE(Work(scanner, t0 + 1001), (QStringList{"agent:s"}));
    }

    // Ghosts do not push live work out of the list, and what ended is not
    // kept for ever.
    void TheNewestWorkIsShownAndTheFinishedIsDropped() {
        const qint64 t0 = 1'800'000'000'000;
        QueuedPrompts scanner;
        QList<QByteArray> lines;
        for (int i = 0; i < 60; ++i) {
            lines.append(Use("Monitor", QString("m%1").arg(i),
                             {{"description", "watch"}}, t0 + i));
        }
        FeedAll(scanner, lines);
        const QJsonArray shown = scanner.Work().ToJson(t0 + 100);
        QCOMPARE(shown.size(), 50);
        QCOMPARE(shown.first().toObject().value("id").toString(), "m10");
        QCOMPARE(shown.last().toObject().value("id").toString(), "m59");

        QueuedPrompts other;
        FeedAll(other,
                {Use("Bash", "s1",
                     {{"command", "x"}, {"run_in_background", true}}, t0),
                 Result("s1", {{"backgroundTaskId", "t1"}}, t0 + 1),
                 Notice("t1", "s1", "completed", "exit code 0", t0 + 2),
                 Use("Agent", "fg", {{"description", "y"}}, t0 + 3),
                 Result("fg", {{"agentId", "a"}}, t0 + 4)});
        QCOMPARE(other.Work().Items().size(), size_t(1));
        // The next call comes after the stay of the finished shell.
        FeedAll(other, {Use("Monitor", "m", {{"description", "z"}},
                            t0 + 2 + BackgroundWork::KEEP_FINISHED_MS + 1)});
        QCOMPARE(other.Work().Items().size(), size_t(1));
        QCOMPARE(other.Work().Items().front().Id, QString("m"));
    }

    // The file that is replaced by a longer one is another file, not a
    // continuation: the size alone does not tell.
    void ANewInodeRestartsTheScan() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath("t.jsonl");
        WriteAll(path, QueuedRecord("uuid-1", "Old"));
        QueuedPrompts scanner;
        QCOMPARE(scanner.Scan(path).size(), 1U);
        const QString other = directory.filePath("other.jsonl");
        WriteAll(other, QueuedRecord("uuid-2", "New one") +
                            QueuedRecord("uuid-3", "New two"));
        QVERIFY(QFile::remove(path));
        QVERIFY(QFile::rename(other, path));
        const std::vector<QueuedPrompt>& prompts = scanner.Scan(path);
        QCOMPARE(prompts.size(), 2U);
        QCOMPARE(prompts[0].Uuid, "src-uuid-2");
        QCOMPARE(prompts[1].Uuid, "src-uuid-3");
    }

    // The prompt sits where the first item of the records after it is, though
    // no thinking was given before the call.
    void AQueuedPromptGoesBeforeTheFirstItemAfterIt() {
        QueuedPrompts scanner;
        ChatList list;
        list.SetQueued(scanner.Scan(Fixture("claude_acp/queued_prompt.jsonl")));
        ApplyRead(list, Reads("queued_prompt")[2]);
        list.FlushQueued();
        QStringList texts;
        QStringList ids;
        for (const QJsonObject& item : list.Items()) {
            ids.append(item.value("id").toString());
            texts.append(item.value("kind").toString() == "tool"
                             ? QStringLiteral("tool")
                             : item.value("text").toString());
        }
        QCOMPARE(ids.join(','), "c0,toolu-2,c2,toolu-3,c4,c5,c6");
        QCOMPARE(texts, (QStringList{"Neutral sample prompt.", "tool",
                                     "Queued while working.", "tool",
                                     "Queued with a picture.", "[image]",
                                     "Neutral sample text."}));
    }

    void AQueuedPromptWithNoRecordAfterItGoesToTheEnd() {
        QueuedPrompts scanner;
        ChatList list;
        list.SetQueued(scanner.Scan(Fixture("claude_acp/queued_prompt.jsonl")));
        ApplyRead(list, Reads("queued_prompt")[0]);
        QCOMPARE(list.Items().size(), 2U);
        list.FlushQueued();
        QCOMPARE(list.Items().size(), 5U);
        QCOMPARE(list.Items()[2].value("text").toString(),
                 "Queued while working.");
        QCOMPARE(list.Items()[4].value("text").toString(), "[image]");
        // Flushed once: a second flush adds nothing.
        list.FlushQueued();
        QCOMPARE(list.Items().size(), 5U);
    }

    void ThePromptThatTheAdapterGivesIsNotShownTwice() {
        QueuedPrompts scanner;
        ChatList list;
        list.SetQueued(scanner.Scan(Fixture("claude_acp/queued_prompt.jsonl")));
        const auto& reads = Reads("queued_prompt");
        ApplyRead(list, reads[0]);
        // The adapter gives it under the source_uuid of the attachment.
        list.Apply({{"sessionUpdate", "user_message_chunk"},
                    {"content", QJsonObject{{"type", "text"},
                                            {"text", "Queued while working."}}},
                    {"messageId", "src-4"}});
        ApplyRead(list, reads[1]);
        list.FlushQueued();
        int count = 0;
        for (const QJsonObject& item : list.Items()) {
            count += item.value("text").toString() == "Queued while working.";
        }
        QCOMPARE(count, 1);
    }

    // The prompts of a file are shown the same in two reads (a read from the
    // start and a read by a cursor): the diff of the lists has no reset.
    void ACursorReadAndAReadFromTheStartGiveTheSameItems() {
        QueuedPrompts scanner;
        const std::vector<QueuedPrompt>& prompts =
            scanner.Scan(Fixture("claude_acp/queued_prompt.jsonl"));
        const auto& reads = Reads("queued_prompt");
        // The file had no prompt when the first read was made.
        ChatList cursor;
        ApplyRead(cursor, reads[0]);
        cursor.FlushQueued();
        cursor.SetQueued(prompts);
        ApplyRead(cursor, reads[1]);
        cursor.FlushQueued();
        // As ChatSessions does it: the prompts of the scan before the read,
        // and those of the scan after it.
        ChatList start;
        start.SetQueued(prompts);
        ApplyRead(start, reads[2]);
        start.SetQueued(prompts);
        start.FlushQueued();
        QCOMPARE(ToArray(cursor.Items()), ToArray(start.Items()));
        const ItemsDiff diff = DiffItems(cursor.Items(), start.Items());
        QVERIFY(!diff.Reset);
        QVERIFY(diff.Items.empty());
    }

    void ALineIsAnUpdateAResponseOrNeither() {
        const Line update = ParseLine(
            R"({"jsonrpc":"2.0","method":"session/update","params":{"sessionId":"s","update":{"sessionUpdate":"plan"}}})");
        QCOMPARE(update.Kind, Line::EKind::Update);
        QCOMPARE(update.SessionId, "s");
        QCOMPARE(update.Update.value("sessionUpdate").toString(), "plan");
        QCOMPARE(ParseLine(R"({"jsonrpc":"2.0","id":2,"result":{}})").Kind,
                 Line::EKind::Response);
        QCOMPARE(ParseLine(R"({"jsonrpc":"2.0","id":2,"method":"x"})").Kind,
                 Line::EKind::Other);
        QCOMPARE(ParseLine("not json").Kind, Line::EKind::Malformed);
        QCOMPARE(ParseLine("[1]").Kind, Line::EKind::Malformed);
        QCOMPARE(ParseLine(R"({"method":"session/update","params":{}})").Kind,
                 Line::EKind::Other);
    }
};

QTEST_GUILESS_MAIN(ChatItemsTest)
#include "chat_items_test.moc"
