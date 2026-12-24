// The model of the chat (plugins/chat/qml_types/chat_model.hpp) and the diffs
// it shows, driven with no QML engine by the event sequences that
// tests/fixtures/chat gives: what the backend sends, as the bus delivers it.

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSignalSpy>
#include <QTest>

#include "chat/model/diff.hpp"
#include "chat/model/item.hpp"
#include "chat/qml_types/chat_model.hpp"

using namespace roost::chat;

namespace {

QVariantList Fixture(const char* name) {
    QFile file(QStringLiteral(CHAT_FIXTURES_DIR "/") +
               QString::fromLatin1(name));
    if (!file.open(QIODevice::ReadOnly)) {
        qFatal("cannot read %s", qPrintable(file.fileName()));
    }
    return QJsonDocument::fromJson(file.readAll()).array().toVariantList();
}

QVariantMap WithStatus(QVariantMap item, const char* status,
                       const QString& output = {}) {
    item["status"] = QString::fromLatin1(status);
    if (output.isEmpty()) {
        item.remove("output");
    } else {
        item["output"] = output;
    }
    return item;
}

QVariantMap Snapshot(qlonglong rev, const QVariantList& items,
                     bool more = false) {
    return {{"rev", rev},
            {"items", items},
            {"more", more},
            {"status", QVariantMap{{"state", "idle"}}},
            {"runtime", QVariantMap{{"state", "ready"}}}};
}

QVariantMap Items(qlonglong rev, const QVariantList& items) {
    return {{"rev", rev}, {"items", items}};
}

QVariantMap Text(qlonglong seq, const QString& kind, const QString& text) {
    return {{"id", QStringLiteral("c%1").arg(seq)},
            {"seq", seq},
            {"kind", kind},
            {"text", text}};
}

QVariant Field(const ChatModel& model, int row, const char* name) {
    const auto roles = model.roleNames();
    for (auto it = roles.cbegin(); it != roles.cend(); ++it) {
        if (it.value() == name) {
            return model.data(model.index(row), it.key());
        }
    }
    return {};  // not a role: the model has no such field
}

QList<qlonglong> Seqs(const ChatModel& model) {
    QList<qlonglong> seqs;
    for (int row = 0; row < model.rowCount(); ++row) {
        seqs.append(Field(model, row, "seq").toLongLong());
    }
    return seqs;
}

QList<qlonglong> Range(qlonglong first, qlonglong last) {
    QList<qlonglong> seqs;
    for (qlonglong seq = first; seq <= last; ++seq) {
        seqs.append(seq);
    }
    return seqs;
}

QVariantList Texts(qlonglong first, qlonglong last) {
    QVariantList items;
    for (qlonglong seq = first; seq <= last; ++seq) {
        items.append(Text(seq, "assistant", QString::number(seq)));
    }
    return items;
}

// The lines of a hunk as "<kind letter><text>", to compare at a glance.
QStringList Lines(const QVariant& hunk) {
    QStringList lines;
    for (const QVariant& line : hunk.toMap().value("lines").toList()) {
        const QVariantMap map = line.toMap();
        lines.append(map.value("kind").toString().at(0).toUpper() +
                     map.value("text").toString());
    }
    return lines;
}

}  // namespace

class ChatModelTest : public QObject {
    Q_OBJECT

private slots:
    // The model
    void TheSnapshotOfAPlainTurnGivesItsRows();
    void TheSnapshotOfAToolCallGivesTheCardWithItsOutput();
    void AToolResultUpdatesTheItemInPlace();
    void WaitingAndBackIsOneItemsEventEach();
    void EventsBeforeTheSnapshotAreKeptAndTheOldOnesDropped();
    void AnEventWithAnOldRevAfterTheSnapshotIsDropped();
    void ResetReplacesTheList();
    void ASeqBeforeTheFirstLoadedIsSkippedAndOneAfterTheLastAdded();
    void AStaleHistoryAnswerIsDropped();
    void TheLastUserRowFollowsTheListThroughAppendAndPrepend();
    void TwoHistoryPagesInARowEndWithMoreFalse();
    void AFailedHistoryAllowsAnotherAsk();
    void AnAnswerForAnOldAskAfterAResetLeavesNoGap();
    void AFailureOfAnOldAskKeepsTheNewOneOpen();
    void TheImagePathIsOfAUserItemOnly();
    void APastedBlockOfAUserItemIsAPartWithNoTags();
    void APastedTagWithNoPairStaysInTheText();
    void ACrLfIsALineBreakInTheParts();
    void AnEmptyBlockAndAPairInsideAnInset();
    void APasteOfTagsWithNoPairIsParsedAtOnce();
    void ThePartsAreCappedInNumberAndInCharacters();
    void ThePinnedTextIsWhatTheBubbleShows();
    void LinesWithAQuoteMarkAreAQuotePart();
    void UnknownValuesOfAToolFallBackToTheDefaults();
    void APlanKeepsItsEntriesAndANewOneMovesToTheEnd();
    void UnknownKindsAndFieldsAreSkipped();
    void StatusAndRuntimeReplaceThePreviousOnes();
    void TheDialogOfAStatusIsACardUntilTheNextStatusDropsIt();
    void TheStatusLineFollowsTheStatus();
    void TheEffortContextAndLimitsFollowTheStatus();
    void TheModelAndEffortAreAskedAndTheSwitchFollowsTheStatus();
    void AwaitSnapshotStartsOverWithANewRev();
    void ASnapshotWithoutRevIsIgnored();
    // The diffs
    void ATruncatedDiffShowsThePathOnly();
    void APatchAndTheTwoTextsBecomeHunks();
    void AUnifiedDiffOfSeveralHunksAndFiles();
    void ADeletedLineThatReadsLikeAFileHeaderStaysInTheHunk();
    void ACountThatIsLeftOutMeansOne();
    void ATextWithoutHunksGivesNoHunks();
    void TwoTextsWithSharedEdgesKeepThreeLinesOfContext();
    void TwoTextsWithNoSharedLinesAreAllDeletedAndAdded();
    void ATextWithNoOldTextIsAllAdded();
    void TextsThatAreTheSameGiveNoHunk();
    void ACrlfDiffHasNoCarriageReturns();
    void OnlyTheFinalNewlineChangedStillGivesAHunk();
};

void ChatModelTest::TheSnapshotOfAPlainTurnGivesItsRows() {
    ChatModel model;
    QSignalSpy loaded(&model, &ChatModel::loadedChanged);
    QVERIFY(!model.loaded());
    model.applySnapshot(Snapshot(3, Fixture("claude_plain_turn.items.json")));
    QCOMPARE(loaded.count(), 1);
    QVERIFY(model.loaded());
    QCOMPARE(model.rev(), 3);
    QCOMPARE(Seqs(model), Range(0, 1));
    QCOMPARE(Field(model, 0, "kind").toString(), "user");
    QCOMPARE(Field(model, 0, "text").toString(), "Neutral sample prompt.");
    QCOMPARE(Field(model, 1, "kind").toString(), "assistant");
    QCOMPARE(Field(model, 1, "id").toString(), "c1");
    QCOMPARE(model.state(), "idle");
    QCOMPARE(model.runtimeState(), "ready");
    QVERIFY(!model.more());
}

void ChatModelTest::TheSnapshotOfAToolCallGivesTheCardWithItsOutput() {
    ChatModel model;
    model.applySnapshot(Snapshot(1, Fixture("claude_tool_call.items.json")));
    QCOMPARE(model.rowCount(), 1);
    QCOMPARE(Field(model, 0, "kind").toString(), "tool");
    QCOMPARE(Field(model, 0, "name").toString(), "Bash");
    QCOMPARE(Field(model, 0, "toolKind").toString(), "execute");
    QCOMPARE(Field(model, 0, "title").toString(), "echo hello");
    QCOMPARE(Field(model, 0, "input").toMap().value("command").toString(),
             "echo hello");
    QCOMPARE(Field(model, 0, "status").toString(), "completed");
    QCOMPARE(Field(model, 0, "output").toString(), "hello");
    QVERIFY(Field(model, 0, "diffs").toList().isEmpty());
}

void ChatModelTest::AToolResultUpdatesTheItemInPlace() {
    QVariantMap done = Fixture("claude_tool_call.items.json").at(0).toMap();
    done["seq"] = 1;  // after the prompt
    ChatModel model;
    model.applySnapshot(
        Snapshot(1, {Text(0, "user", "run it"), WithStatus(done, "pending")}));
    QCOMPARE(Field(model, 1, "status").toString(), "pending");
    QVERIFY(!Field(model, 1, "output").isValid());

    QSignalSpy inserted(&model, &ChatModel::rowsInserted);
    QSignalSpy changed(&model, &ChatModel::dataChanged);
    QSignalSpy reset(&model, &ChatModel::modelReset);
    model.applyEvent("items", Items(2, {done}));
    QCOMPARE(Seqs(model), Range(0, 1));
    QCOMPARE(Field(model, 1, "status").toString(), "completed");
    QCOMPARE(Field(model, 1, "output").toString(), "hello");
    QCOMPARE(changed.count(), 1);
    QCOMPARE(changed.at(0).at(0).toModelIndex().row(), 1);
    QCOMPARE(inserted.count(), 0);
    QCOMPARE(reset.count(), 0);
}

void ChatModelTest::WaitingAndBackIsOneItemsEventEach() {
    const QVariantMap done =
        Fixture("claude_tool_call.items.json").at(0).toMap();
    ChatModel model;
    model.applySnapshot(Snapshot(1, {WithStatus(done, "pending")}));
    QSignalSpy changed(&model, &ChatModel::dataChanged);

    model.applyEvent("items", Items(2, {WithStatus(done, "waiting")}));
    model.applyEvent(
        "status",
        {{"rev", 3}, {"state", "blocked"}, {"detail", "permission prompt"}});
    QCOMPARE(Field(model, 0, "status").toString(), "waiting");
    QCOMPARE(model.state(), "blocked");
    QCOMPARE(model.detail(), "permission prompt");
    QCOMPARE(changed.count(), 1);

    model.applyEvent("items", Items(4, {WithStatus(done, "pending")}));
    model.applyEvent("status", {{"rev", 5}, {"state", "working"}});
    QCOMPARE(Field(model, 0, "status").toString(), "pending");
    QCOMPARE(model.state(), "working");
    QCOMPARE(model.detail(), "");
    QCOMPARE(changed.count(), 2);
    QCOMPARE(model.rowCount(), 1);
    QCOMPARE(model.rev(), 5);
}

void ChatModelTest::EventsBeforeTheSnapshotAreKeptAndTheOldOnesDropped() {
    ChatModel model;
    QSignalSpy inserted(&model, &ChatModel::rowsInserted);
    // The panel subscribed first: two events older than the snapshot, two
    // newer.
    model.applyEvent("items", Items(4, {Text(3, "assistant", "old")}));
    model.applyEvent("status", {{"rev", 5}, {"state", "failed"}});
    model.applyEvent("items", Items(6, {Text(3, "assistant", "three")}));
    model.applyRuntime({{"state", "installing"}});
    model.applyEvent("status", {{"rev", 7}, {"state", "working"}});
    QCOMPARE(model.rowCount(), 0);
    QCOMPARE(inserted.count(), 0);
    QVERIFY(!model.loaded());
    QCOMPARE(model.state(), "");

    model.applySnapshot(Snapshot(5, Texts(0, 2)));
    QCOMPARE(Seqs(model), Range(0, 3));
    QCOMPARE(Field(model, 3, "text").toString(), "three");
    QCOMPARE(model.state(), "working");
    // The runtime event came after the snapshot was asked for: the newest.
    QCOMPARE(model.runtimeState(), "installing");
    QCOMPARE(model.rev(), 7);
}

void ChatModelTest::AnEventWithAnOldRevAfterTheSnapshotIsDropped() {
    ChatModel model;
    model.applySnapshot(Snapshot(5, Texts(0, 1)));
    model.applyEvent("items", Items(5, {Text(2, "assistant", "same rev")}));
    model.applyEvent("items", Items(3, {Text(1, "assistant", "older")}));
    QCOMPARE(Seqs(model), Range(0, 1));
    QCOMPARE(Field(model, 1, "text").toString(), "1");
    model.applyEvent("items", Items(6, {Text(2, "assistant", "new")}));
    model.applyEvent("items", Items(6, {Text(3, "assistant", "twice")}));
    QCOMPARE(Seqs(model), Range(0, 2));
    // An event of a kind this model does not know is not applied.
    model.applyEvent("delta", Items(7, {Text(3, "assistant", "x")}));
    QCOMPARE(model.rev(), 6);
}

void ChatModelTest::ResetReplacesTheList() {
    ChatModel model;
    model.applySnapshot(Snapshot(2, Texts(0, 4), true));
    QVERIFY(model.more());
    QSignalSpy reset(&model, &ChatModel::modelReset);
    model.applyEvent("reset",
                     {{"rev", 3}, {"items", Texts(0, 1)}, {"more", false}});
    QCOMPARE(reset.count(), 1);
    QCOMPARE(Seqs(model), Range(0, 1));
    QVERIFY(!model.more());
    QCOMPARE(model.rev(), 3);
}

void ChatModelTest::ASeqBeforeTheFirstLoadedIsSkippedAndOneAfterTheLastAdded() {
    ChatModel model;
    model.applySnapshot(Snapshot(1, Texts(10, 12), true));
    model.applyEvent("items", Items(2, {Text(5, "assistant", "earlier"),
                                        Text(13, "assistant", "next"),
                                        Text(11, "assistant", "again")}));
    QCOMPARE(Seqs(model), (QList<qlonglong>{10, 11, 12, 13}));
    QCOMPARE(Field(model, 1, "text").toString(), "again");
}

void ChatModelTest::TheLastUserRowFollowsTheListThroughAppendAndPrepend() {
    ChatModel model;
    QSignalSpy changed(&model, &ChatModel::lastUserChanged);
    model.applySnapshot(Snapshot(1, Texts(10, 12), true));
    QCOMPARE(model.lastUserRow(), -1);
    QCOMPARE(model.lastUserText(), QString());

    // An answer after the prompt does not move it; a newer prompt does.
    model.applyEvent("items", Items(2, {Text(13, "user", "first")}));
    QCOMPARE(model.lastUserRow(), 3);
    model.applyEvent("items", Items(3, {Text(14, "assistant", "answer")}));
    QCOMPARE(model.lastUserRow(), 3);
    QCOMPARE(model.lastUserText(), "first");
    model.applyEvent("items", Items(4, {Text(15, "user", "second")}));
    QCOMPARE(model.lastUserRow(), 5);
    QCOMPARE(model.lastUserText(), "second");

    // A page of history shifts the row by its size; an older prompt in it
    // is not the last one.
    QVERIFY(model.loadOlder());
    model.applyHistory(10, {{"rev", 4},
                            {"items", QVariantList{Text(8, "user", "old"),
                                                   Text(9, "assistant", "x")}},
                            {"more", false}});
    QCOMPARE(model.lastUserRow(), 7);
    QCOMPARE(model.lastUserText(), "second");

    // A reset to a list without a prompt.
    model.applyEvent("reset", {{"rev", 5}, {"items", Texts(0, 1)}});
    QCOMPARE(model.lastUserRow(), -1);
    QVERIFY(changed.count() >= 4);
}

void ChatModelTest::AStaleHistoryAnswerIsDropped() {
    ChatModel model;
    QVERIFY(!model.loadOlder());  // no snapshot yet
    model.applySnapshot(Snapshot(4, Texts(10, 12), true));
    QSignalSpy asked(&model, &ChatModel::historyRequested);
    QVERIFY(model.loadOlder());
    QCOMPARE(asked.count(), 1);
    QCOMPARE(asked.at(0).at(0).toLongLong(), 10);
    QVERIFY(model.loadingHistory());
    QVERIFY(!model.loadOlder());  // one page at a time
    QCOMPARE(asked.count(), 1);

    // A reset takes the request back; the answer to it comes afterwards.
    model.applyEvent("reset",
                     {{"rev", 5}, {"items", Texts(0, 1)}, {"more", true}});
    QVERIFY(!model.loadingHistory());
    model.applyHistory(10,
                       {{"rev", 4}, {"items", Texts(0, 0)}, {"more", false}});
    QCOMPARE(Seqs(model), Range(0, 1));
    QVERIFY(model.more());

    // Asked again after the reset: the answer read before it is still dropped
    // and the new request stays open.
    QVERIFY(model.loadOlder());
    model.applyHistory(10,
                       {{"rev", 4}, {"items", Texts(0, 0)}, {"more", false}});
    QCOMPARE(Seqs(model), Range(0, 1));
    QVERIFY(model.loadingHistory());
    QVERIFY(model.more());
}

void ChatModelTest::TwoHistoryPagesInARowEndWithMoreFalse() {
    ChatModel model;
    model.applySnapshot(Snapshot(1, Texts(40, 42), true));
    QSignalSpy asked(&model, &ChatModel::historyRequested);

    QVERIFY(model.loadOlder());
    QCOMPARE(asked.at(0).at(0).toLongLong(), 40);
    // The page overlaps the loaded items: only the ones before the first count.
    model.applyHistory(40,
                       {{"rev", 1}, {"items", Texts(20, 40)}, {"more", true}});
    QCOMPARE(Seqs(model), Range(20, 42));
    QVERIFY(model.more());
    QVERIFY(!model.loadingHistory());

    QVERIFY(model.loadOlder());
    QCOMPARE(asked.at(1).at(0).toLongLong(), 20);
    model.applyHistory(20,
                       {{"rev", 1}, {"items", Texts(0, 19)}, {"more", false}});
    QCOMPARE(Seqs(model), Range(0, 42));
    QVERIFY(!model.more());
    QVERIFY(!model.loadOlder());
    QCOMPARE(asked.count(), 2);
    // An answer nobody asked for changes nothing.
    model.applyHistory(0, {{"rev", 1}, {"items", Texts(0, 1)}, {"more", true}});
    QVERIFY(!model.more());
}

void ChatModelTest::AFailedHistoryAllowsAnotherAsk() {
    ChatModel model;
    model.applySnapshot(Snapshot(1, Texts(5, 6), true));
    QVERIFY(model.loadOlder());
    model.historyFailed(5);
    QVERIFY(!model.loadingHistory());
    QVERIFY(model.loadOlder());
}

void ChatModelTest::AnAnswerForAnOldAskAfterAResetLeavesNoGap() {
    ChatModel model;
    model.applySnapshot(Snapshot(1, Texts(250, 252), true));
    QSignalSpy asked(&model, &ChatModel::historyRequested);
    QVERIFY(model.loadOlder());
    QCOMPARE(asked.at(0).at(0).toLongLong(), 250);
    model.applyEvent("reset",
                     {{"rev", 2}, {"items", Texts(800, 801)}, {"more", true}});
    QVERIFY(model.loadOlder());
    QCOMPARE(asked.at(1).at(0).toLongLong(), 800);

    // The answer to the first ask has a rev that is not below the reset's.
    model.applyHistory(250,
                       {{"rev", 2}, {"items", Texts(50, 249)}, {"more", true}});
    QCOMPARE(Seqs(model), Range(800, 801));
    QVERIFY(model.loadingHistory());

    model.applyHistory(
        800, {{"rev", 2}, {"items", Texts(600, 799)}, {"more", true}});
    QCOMPARE(Seqs(model), Range(600, 801));
    QVERIFY(!model.loadingHistory());
}

void ChatModelTest::AFailureOfAnOldAskKeepsTheNewOneOpen() {
    ChatModel model;
    model.applySnapshot(Snapshot(1, Texts(250, 252), true));
    QVERIFY(model.loadOlder());
    model.applyEvent("reset",
                     {{"rev", 2}, {"items", Texts(800, 801)}, {"more", true}});
    QVERIFY(model.loadOlder());
    model.historyFailed(250);
    QVERIFY(model.loadingHistory());
    QVERIFY(!model.loadOlder());
    model.historyFailed(800);
    QVERIFY(!model.loadingHistory());
}

void ChatModelTest::TheImagePathIsOfAUserItemOnly() {
    QVariantMap user{{"id", "c0"},
                     {"seq", 0},
                     {"kind", "user"},
                     {"text", "[image]"},
                     {"imagePath", "/tmp/a.png"}};
    QVariantMap assistant{{"id", "c1"},
                          {"seq", 1},
                          {"kind", "assistant"},
                          {"text", "x"},
                          {"imagePath", "/tmp/a.png"}};
    QVariantMap wrong{{"id", "c2"},
                      {"seq", 2},
                      {"kind", "user"},
                      {"text", "y"},
                      {"imagePath", 5}};
    ChatModel model;
    model.applySnapshot(Snapshot(1, {user, assistant, wrong}));
    QCOMPARE(Field(model, 0, "imagePath").toString(), "/tmp/a.png");
    QVERIFY(!Field(model, 1, "imagePath").isValid());
    QVERIFY(!Field(model, 2, "imagePath").isValid());
}

namespace {

// "kind:text" of each part, joined with "|".
QString FlatParts(const QVariantList& parts) {
    QStringList flat;
    for (const QVariant& part : parts) {
        const QVariantMap map = part.toMap();
        // A pasted part shows its own parts in brackets.
        flat.append(map.value("kind").toString() + ":" +
                    (map.contains("parts")
                         ? "[" + FlatParts(map.value("parts").toList()) + "]"
                         : map.value("text").toString()));
    }
    return flat.join('|');
}

QString Flat(const QString& text) {
    return FlatParts(roost::chat::UserTextParts(text));
}

}  // namespace

void ChatModelTest::APastedBlockOfAUserItemIsAPartWithNoTags() {
    QCOMPARE(Flat("see\n<pasted_content id=\"5cd8\">\nlog 1\nlog 2\n"
                  "</pasted_content id=\"5cd8\">\nand why?"),
             "text:see|pasted:[text:log 1\nlog 2]|text:and why?");
    QCOMPARE(Flat("<pasted_content id=\"a\">A</pasted_content id=\"a\">"
                  " x <pasted_content id=\"b\">B</pasted_content id=\"b\">"),
             "pasted:[text:A]|text: x |pasted:[text:B]");
    QCOMPARE(Flat("plain\ntext"), "text:plain\ntext");
    // The item of the model has them, and the text is as it was.
    QVariantMap user{
        {"id", "c0"},
        {"seq", 0},
        {"kind", "user"},
        {"text", "<pasted_content id=\"1\">P</pasted_content id=\"1\">"}};
    ChatModel model;
    model.applySnapshot(Snapshot(1, {user}));
    QCOMPARE(Field(model, 0, "parts").toList().size(), 1);
    QCOMPARE(Field(model, 0, "parts").toList().at(0).toMap().value("kind"),
             "pasted");
    QVERIFY(Field(model, 0, "text").toString().contains("<pasted_content"));
}

void ChatModelTest::APastedTagWithNoPairStaysInTheText() {
    QCOMPARE(Flat("a <pasted_content id=\"1\">b"),
             "text:a <pasted_content id=\"1\">b");
    QCOMPARE(Flat("<pasted_content id=\"1\">b</pasted_content id=\"2\">"),
             "text:<pasted_content id=\"1\">b</pasted_content id=\"2\">");
    // An open with no pair, then a pair.
    QCOMPARE(Flat("<pasted_content id=\"1\">x <pasted_content id=\"2\">y"
                  "</pasted_content id=\"2\">"),
             "text:<pasted_content id=\"1\">x |pasted:[text:y]");
}

void ChatModelTest::ACrLfIsALineBreakInTheParts() {
    QCOMPARE(Flat("see\r\n<pasted_content id=\"1\">\r\nlog 1\r\nlog 2\r\n"
                  "</pasted_content id=\"1\">\r\nwhy?"),
             "text:see|pasted:[text:log 1\nlog 2]|text:why?");
    QCOMPARE(Flat("> a\r\n> b\r\nc\r\nd"), "quote:a\nb|text:c\nd");
}

// Kept as it was: a block with nothing in it is no part and its tags go (the
// text round it stays two parts); the
// first close of the same id ends a block, so a pair with another id inside is
// text of the inset, tags as they are.
void ChatModelTest::AnEmptyBlockAndAPairInsideAnInset() {
    QCOMPARE(Flat("a<pasted_content id=\"1\"></pasted_content id=\"1\">b"),
             "text:a|text:b");
    QCOMPARE(Flat("<pasted_content id=\"1\">\n\n</pasted_content id=\"1\">"),
             "");
    QCOMPARE(Flat("<pasted_content id=\"1\">x<pasted_content id=\"2\">y"
                  "</pasted_content id=\"2\">z</pasted_content id=\"1\">"),
             "pasted:[text:x<pasted_content id=\"2\">y"
             "</pasted_content id=\"2\">z]");
}

// A lot of opens with no close: each is looked up among the closes of its own
// id, so the work does not grow with the square of the text.
void ChatModelTest::APasteOfTagsWithNoPairIsParsedAtOnce() {
    const QString open = "<pasted_content id=\"a\">\n";
    QString text;
    while (text.size() < 60000) {
        text += open;
    }
    const QVariantList parts = roost::chat::UserTextParts(text);
    QCOMPARE(parts.size(), 1);
    QCOMPARE(parts.at(0).toMap().value("text").toString(), text);
    // Opens of many ids, and the close of the last one only.
    QString many;
    for (int id = 0; many.size() < 60000; ++id) {
        many += QString("<pasted_content id=\"%1\">").arg(id);
    }
    many += "</pasted_content id=\"0\">";
    QCOMPARE(roost::chat::UserTextParts(many).size(), 1);
    QCOMPARE(roost::chat::UserTextParts(many).at(0).toMap().value("kind"),
             "pasted");
}

void ChatModelTest::ThePartsAreCappedInNumberAndInCharacters() {
    QString lines;
    while (lines.size() < 100000) {
        lines += "> q\nx\n";
    }
    const QVariantList parts = roost::chat::UserTextParts(lines);
    QVERIFY2(parts.size() <= 70, qPrintable(QString::number(parts.size())));
    QVERIFY(parts.size() >= 60);
    // The rest of the lines is one text part as it is, not dropped.
    const QVariantMap last = parts.last().toMap();
    QCOMPARE(last.value("kind"), "text");
    QVERIFY(last.value("text").toString().contains("> q\nx\n> q"));
    qsizetype total = 0;
    for (const QVariant& part : parts) {
        total += part.toMap().value("text").toString().size();
    }
    QVERIFY(total <= 65536);
    QVERIFY(total > 50000);
    // The same for the parts of blocks.
    QString blocks;
    for (int id = 0; id < 500; ++id) {
        blocks += QString(
                      "<pasted_content id=\"%1\">p</pasted_content "
                      "id=\"%1\">\n")
                      .arg(id);
    }
    const QVariantList many = roost::chat::UserTextParts(blocks);
    QVERIFY2(many.size() <= 70, qPrintable(QString::number(many.size())));
    // The item keeps the whole text for what needs the original.
    QVariantMap user{
        {"id", "c0"}, {"seq", 0}, {"kind", "user"}, {"text", lines}};
    ChatModel model;
    model.applySnapshot(Snapshot(1, {user}));
    QCOMPARE(Field(model, 0, "text").toString(), lines);
}

void ChatModelTest::ThePinnedTextIsWhatTheBubbleShows() {
    const QString raw =
        "see\n<pasted_content id=\"1\">\n> a\nb\n</pasted_content id=\"1\">\n"
        "> why?";
    ChatModel model;
    QSignalSpy changed(&model, &ChatModel::lastUserChanged);
    model.applySnapshot(Snapshot(1, {Text(0, "user", raw)}));
    QCOMPARE(model.lastUserShown(), "see\na\nb\nwhy?");
    // The original is for copying.
    QCOMPARE(model.lastUserText(), raw);
}

void ChatModelTest::LinesWithAQuoteMarkAreAQuotePart() {
    QCOMPARE(Flat("> `one`\n> two\nreply\n>\n> three"),
             "quote:`one`\ntwo|text:reply|quote:\nthree");
    // A quote inside a pasted block is a quote part of the block, the rest of
    // the paste stays as it is.
    QCOMPARE(Flat("<pasted_content id=\"1\">\nhead\n> `a`\n> b\ntail\n"
                  "</pasted_content id=\"1\">\nwhy?"),
             "pasted:[text:head|quote:`a`\nb|text:tail]|text:why?");
    QCOMPARE(Flat("<pasted_content id=\"1\">> q</pasted_content id=\"1\">"),
             "pasted:[quote:q]");
}

void ChatModelTest::UnknownValuesOfAToolFallBackToTheDefaults() {
    QVariantMap tool = Fixture("claude_tool_call.items.json").at(0).toMap();
    tool["toolKind"] = "teleport";
    tool["status"] = "exploding";
    tool["input"] = "not an object";
    ChatModel model;
    model.applySnapshot(Snapshot(1, {tool}));
    QCOMPARE(Field(model, 0, "toolKind").toString(), "other");
    QCOMPARE(Field(model, 0, "status").toString(), "pending");
    QCOMPARE(Field(model, 0, "input").typeId(), QMetaType::QVariantMap);
    QVERIFY(Field(model, 0, "input").toMap().isEmpty());
}

void ChatModelTest::APlanKeepsItsEntriesAndANewOneMovesToTheEnd() {
    const auto plan = [](const QString& second) {
        return QVariantMap{
            {"id", "p"},
            {"seq", 1},
            {"kind", "plan"},
            {"entries",
             QVariantList{
                 QVariantMap{{"content", "One"}, {"status", "completed"}},
                 QVariantMap{{"content", "Two"}, {"status", second}},
                 QVariantMap{{"content", "Three"}, {"status", "exploding"}}}}};
    };
    ChatModel model;
    model.applySnapshot(Snapshot(1, {Text(0, "user", "go"), plan("pending")}));
    QCOMPARE(Field(model, 1, "kind").toString(), "plan");
    QVariantList entries = Field(model, 1, "entries").toList();
    QCOMPARE(entries.size(), 3);
    QCOMPARE(entries[0].toMap().value("content").toString(), "One");
    QCOMPARE(entries[0].toMap().value("status").toString(), "completed");
    QCOMPARE(entries[1].toMap().value("status").toString(), "pending");
    // An unknown status is pending.
    QCOMPARE(entries[2].toMap().value("status").toString(), "pending");

    // The backend empties the old slot and gives the plan a new `seq`.
    QVariantMap moved = plan("in_progress");
    moved["seq"] = 3;
    moved["id"] = "p3";
    QVariantMap emptied = plan("pending");
    emptied["entries"] = QVariantList{};
    model.applyEvent(
        "items", Items(2, {emptied, Text(2, "assistant", "Between."), moved}));
    QCOMPARE(model.rowCount(), 3);
    int plans = 0;
    for (int row = 0; row < model.rowCount(); ++row) {
        plans += Field(model, row, "kind").toString() == "plan";
    }
    QCOMPARE(plans, 1);
    QCOMPARE(Field(model, 2, "kind").toString(), "plan");
    entries = Field(model, 2, "entries").toList();
    QCOMPARE(entries[1].toMap().value("status").toString(), "in_progress");

    // An empty plan is no row, in a snapshot as well.
    ChatModel fresh;
    fresh.applySnapshot(Snapshot(1, {Text(0, "user", "go"), emptied}));
    QCOMPARE(fresh.rowCount(), 1);
}

void ChatModelTest::UnknownKindsAndFieldsAreSkipped() {
    QVariantMap withExtras = Text(1, "assistant", "kept");
    withExtras["futureField"] = QVariantMap{{"x", 1}};
    ChatModel model;
    model.applySnapshot(Snapshot(
        1, {Text(0, "user", "first"), withExtras,
            Text(2, "hologram", "unknown kind"),
            QVariantMap{{"id", "no-seq"}, {"kind", "assistant"}},
            QVariantMap{{"seq", 3}, {"kind", "assistant"}},
            QVariantMap{{"id", "c4"}, {"seq", -1}, {"kind", "assistant"}},
            Text(5, "notice", "careful")}));
    QCOMPARE(Seqs(model), (QList<qlonglong>{0, 1, 5}));
    QCOMPARE(Field(model, 1, "text").toString(), "kept");
    QVERIFY(!Field(model, 1, "futureField").isValid());
    QCOMPARE(Field(model, 2, "level").toString(), "info");

    model.applyEvent("items", Items(2, {Text(6, "hologram", "x"),
                                        Text(7, "assistant", "after")}));
    QCOMPARE(Seqs(model), (QList<qlonglong>{0, 1, 5, 7}));
    // An item of a kind it does not know does not replace a known one.
    model.applyEvent("items", Items(3, {Text(1, "hologram", "x")}));
    QCOMPARE(Field(model, 1, "text").toString(), "kept");
}

void ChatModelTest::TheDialogOfAStatusIsACardUntilTheNextStatusDropsIt() {
    ChatModel model;
    model.applySnapshot(Snapshot(1, {}));
    QVERIFY(model.dialog().isEmpty());
    QSignalSpy status(&model, &ChatModel::statusChanged);
    model.applyEvent(
        "status",
        {{"rev", 2},
         {"state", "blocked"},
         {"dialog",
          QVariantMap{
              {"id", "7"},
              {"kind", "permission"},
              {"tool", "Edit"},
              {"summary", "/a.txt"},
              {"noSandbox", true},
              {"suggestions", QVariantList{"mode acceptEdits", 5}},
              {"diffs", QVariantList{QVariantMap{{"path", "/a.txt"},
                                                 {"oldText", "a\nb\n"},
                                                 {"newText", "a\nc\n"}}}}}}});
    QCOMPARE(model.dialog().value("id"), "7");
    QCOMPARE(model.dialog().value("kind"), "permission");
    QCOMPARE(model.dialog().value("noSandbox"), true);
    QCOMPARE(model.dialog().value("inBackground"), false);
    QCOMPARE(model.dialog().value("suggestions").toList(),
             QVariantList{"mode acceptEdits"});
    const QVariantList diffs = model.dialog().value("diffs").toList();
    QCOMPARE(diffs.size(), 1);
    QVERIFY(!diffs.at(0).toMap().value("hunks").toList().isEmpty());
    // A card of a kind the model does not know, or with no id, is no card.
    model.applyEvent("status",
                     {{"rev", 3},
                      {"state", "blocked"},
                      {"dialog", QVariantMap{{"id", "8"}, {"kind", "other"}}}});
    QVERIFY(model.dialog().isEmpty());
    model.applyEvent("status",
                     {{"rev", 4},
                      {"state", "blocked"},
                      {"dialog", QVariantMap{{"id", "9"}, {"kind", "plan"}}}});
    QCOMPARE(model.dialog().value("id"), "9");
    model.applyEvent("status", {{"rev", 5}, {"state", "working"}});
    QVERIFY(model.dialog().isEmpty());
    QCOMPARE(status.count(), 4);
}

// The status line of Claude Code comes in `status` as the backend cut it, and
// goes with the status that has none.
void ChatModelTest::TheStatusLineFollowsTheStatus() {
    ChatModel model;
    model.applySnapshot(Snapshot(1, {}));
    QSignalSpy changed(&model, &ChatModel::statusChanged);
    QVERIFY(model.statusLine().isEmpty());
    const QVariantMap line{
        {"rows",
         // A QVariant, so that a clang before 20 nests the row (CWG 2137).
         QVariantList{
             QVariant(QVariantList{QVariantMap{{"t", "main"}, {"fg", 2}}})}},
        {"padding", 1}};
    model.applyEvent("status",
                     {{"rev", 2}, {"state", "idle"}, {"statusLine", line}});
    QCOMPARE(model.statusLine(), line);
    QCOMPARE(changed.count(), 1);
    // The same again: no change.
    model.applyEvent("status",
                     {{"rev", 3}, {"state", "idle"}, {"statusLine", line}});
    QCOMPARE(changed.count(), 1);
    model.applyEvent("status", {{"rev", 4}, {"state", "idle"}});
    QVERIFY(model.statusLine().isEmpty());
    QCOMPARE(changed.count(), 2);
}

void ChatModelTest::TheEffortContextAndLimitsFollowTheStatus() {
    ChatModel model;
    model.applySnapshot(Snapshot(1, {}));
    QSignalSpy changed(&model, &ChatModel::statusChanged);
    // The shape of `status` (07-agent-adapters.md).
    const QVariantMap context{{"tokens", 264000},
                              {"cacheRead", 263000},
                              {"window", 1000000},
                              {"compactWindow", 400000},
                              {"usedPercentage", 66}};
    const QVariantMap limits{
        {"fiveHour",
         QVariantMap{{"usedPercentage", 4.0}, {"resetsAt", 1900000000}}}};
    const QVariantMap status{{"state", "idle"},
                             {"modelName", "Opus 5.6"},
                             {"effort", "high"},
                             {"context", context},
                             {"limits", limits}};
    QVariantMap event = status;
    event.insert("rev", 2);
    model.applyEvent("status", event);
    QCOMPARE(model.property("modelName").toString(), "Opus 5.6");
    QCOMPARE(model.property("effort").toString(), "high");
    QCOMPARE(model.property("context").toMap(), context);
    QCOMPARE(model.property("limits").toMap(), limits);
    QCOMPARE(changed.count(), 1);
    // The same again: no change.
    event.insert("rev", 3);
    model.applyEvent("status", event);
    QCOMPARE(changed.count(), 1);
    model.applyEvent("status", {{"rev", 4}, {"state", "idle"}});
    QCOMPARE(model.property("modelName").toString(), "");
    QCOMPARE(model.property("effort").toString(), "");
    QVERIFY(model.property("context").toMap().isEmpty());
    QVERIFY(model.property("limits").toMap().isEmpty());
    QCOMPARE(changed.count(), 2);
}

void ChatModelTest::TheModelAndEffortAreAskedAndTheSwitchFollowsTheStatus() {
    ChatModel model;
    model.applySnapshot(Snapshot(1, {}));
    QSignalSpy models(&model, &ChatModel::modelRequested);
    QSignalSpy efforts(&model, &ChatModel::effortRequested);
    model.setModel("sonnet");
    model.setEffort("medium");
    QCOMPARE(models.count(), 1);
    QCOMPARE(models.at(0).at(0).toString(), "sonnet");
    QCOMPARE(efforts.count(), 1);
    QCOMPARE(efforts.at(0).at(0).toString(), "medium");

    QSignalSpy changed(&model, &ChatModel::statusChanged);
    const QVariantMap switching{
        {"kind", "model"}, {"to", "sonnet"}, {"state", "pending"}};
    model.applyEvent("status",
                     {{"rev", 2}, {"state", "idle"}, {"switching", switching}});
    QCOMPARE(model.property("switching").toMap(), switching);
    model.applyEvent("status", {{"rev", 3}, {"state", "idle"}});
    QVERIFY(model.property("switching").toMap().isEmpty());
    QCOMPARE(changed.count(), 2);

    const QStringList aliases{"opus", "sonnet"};
    const QStringList levels{"low", "high"};
    model.applyEvent("status", {{"rev", 4},
                                {"state", "idle"},
                                {"models", aliases},
                                {"efforts", levels}});
    QCOMPARE(model.property("models").toStringList(), aliases);
    QCOMPARE(model.property("efforts").toStringList(), levels);
}

void ChatModelTest::StatusAndRuntimeReplaceThePreviousOnes() {
    ChatModel model;
    model.applySnapshot(Snapshot(1, {}));
    QSignalSpy status(&model, &ChatModel::statusChanged);
    QSignalSpy runtime(&model, &ChatModel::runtimeChanged);

    model.applyEvent("status",
                     {{"rev", 2},
                      {"state", "failed"},
                      {"problem", "an update is larger than 16 MiB"}});
    QCOMPARE(model.state(), "failed");
    QCOMPARE(model.problem(), "an update is larger than 16 MiB");
    model.applyEvent("status", {{"rev", 3}, {"state", "idle"}});
    QCOMPARE(model.problem(), "");
    QCOMPARE(status.count(), 2);

    model.applyRuntime({{"state", "consent"},
                        {"adapterVersion", "0.40.0"},
                        {"downloadBytes", 184000000.0},
                        {"receivedBytes", 1000.0}});
    QCOMPARE(model.receivedBytes(), 1000);
    QCOMPARE(model.runtimeState(), "consent");
    QCOMPARE(model.adapterVersion(), "0.40.0");
    QCOMPARE(model.downloadBytes(), 184000000);
    model.applyRuntime(
        {{"state", "failed"}, {"problem", "archive sha256 mismatch"}});
    QCOMPARE(model.runtimeState(), "failed");
    QCOMPARE(model.runtimeProblem(), "archive sha256 mismatch");
    QCOMPARE(model.adapterVersion(), "");
    QCOMPARE(model.downloadBytes(), 0);
    QCOMPARE(model.receivedBytes(), 0);
    QCOMPARE(runtime.count(), 2);
}

void ChatModelTest::AwaitSnapshotStartsOverWithANewRev() {
    ChatModel model;
    model.applySnapshot(Snapshot(50, Texts(0, 2)));
    model.awaitSnapshot();
    QVERIFY(!model.loaded());
    QCOMPARE(model.rowCount(), 3);  // stays on show
    // The new process of the backend counts from the start again.
    model.applyEvent("items", Items(2, {Text(3, "assistant", "kept")}));
    model.applySnapshot(Snapshot(1, Texts(0, 1)));
    QCOMPARE(Seqs(model), (QList<qlonglong>{0, 1, 3}));
    QCOMPARE(model.rev(), 2);
    model.applyEvent("items", Items(3, {Text(4, "assistant", "next")}));
    QCOMPARE(Seqs(model), (QList<qlonglong>{0, 1, 3, 4}));
}

void ChatModelTest::ASnapshotWithoutRevIsIgnored() {
    ChatModel model;
    QTest::ignoreMessage(QtWarningMsg, "chat: a snapshot has no rev; ignored");
    model.applySnapshot({{"items", Texts(0, 1)}});
    QVERIFY(!model.loaded());
    QCOMPARE(model.rowCount(), 0);
}

void ChatModelTest::ATruncatedDiffShowsThePathOnly() {
    QVariantMap tool = Fixture("claude_tool_call.items.json").at(0).toMap();
    tool["toolKind"] = "edit";
    tool["diffs"] =
        QVariantList{QVariantMap{{"path", "/src/big.cpp"}, {"truncated", true}},
                     QVariantMap{{"path", "/src/cut.cpp"},
                                 {"truncated", true},
                                 {"oldText", "a\n"},
                                 {"newText", "b\n"}}};
    ChatModel model;
    model.applySnapshot(Snapshot(1, {tool}));
    const QVariantList diffs = Field(model, 0, "diffs").toList();
    QCOMPARE(diffs.size(), 2);
    for (const QVariant& diff : diffs) {
        QVERIFY(diff.toMap().value("truncated").toBool());
        QVERIFY(diff.toMap().value("hunks").toList().isEmpty());
    }
    QCOMPARE(diffs.at(0).toMap().value("path").toString(), "/src/big.cpp");
}

void ChatModelTest::APatchAndTheTwoTextsBecomeHunks() {
    QVariantMap tool = Fixture("claude_tool_call.items.json").at(0).toMap();
    tool["diffs"] = QVariantList{
        QVariantMap{{"path", "a.txt"},
                    {"patch", "@@ -1,2 +1,2 @@\n one\n-two\n+TWO\n"}},
        QVariantMap{
            {"path", "b.txt"}, {"oldText", "x\ny\n"}, {"newText", "x\nz\n"}},
        QVariantMap{{"path", ""}, {"newText", "no path, skipped"}}};
    ChatModel model;
    model.applySnapshot(Snapshot(1, {tool}));
    const QVariantList diffs = Field(model, 0, "diffs").toList();
    QCOMPARE(diffs.size(), 2);
    const QVariantList patch = diffs.at(0).toMap().value("hunks").toList();
    QCOMPARE(patch.size(), 1);
    QCOMPARE(Lines(patch.at(0)), (QStringList{"Cone", "Dtwo", "ATWO"}));
    const QVariantList texts = diffs.at(1).toMap().value("hunks").toList();
    QCOMPARE(texts.size(), 1);
    QCOMPARE(Lines(texts.at(0)), (QStringList{"Cx", "Dy", "Az"}));
}

void ChatModelTest::AUnifiedDiffOfSeveralHunksAndFiles() {
    const QVariantList hunks =
        ParseUnifiedDiff(QStringLiteral("diff --git a/a.txt b/a.txt\n"
                                        "index 1111111..2222222 100644\n"
                                        "--- a/a.txt\n"
                                        "+++ b/a.txt\n"
                                        "@@ -1,3 +1,3 @@ void f()\n"
                                        " one\n"
                                        "-two\n"
                                        "+TWO\n"
                                        " three\n"
                                        "@@ -10,2 +10,3 @@\n"
                                        " ten\n"
                                        " eleven\n"
                                        "+twelve\n"
                                        "diff --git a/b.txt b/b.txt\n"
                                        "--- a/b.txt\n"
                                        "+++ b/b.txt\n"
                                        "@@ -1 +1 @@\n"
                                        "-old\n"
                                        "+new\n"
                                        "\\ No newline at end of file\n"));
    QCOMPARE(hunks.size(), 3);
    QCOMPARE(hunks.at(0).toMap().value("header").toString(),
             "@@ -1,3 +1,3 @@ void f()");
    QCOMPARE(Lines(hunks.at(0)),
             (QStringList{"Cone", "Dtwo", "ATWO", "Cthree"}));
    const QVariantList first = hunks.at(0).toMap().value("lines").toList();
    QCOMPARE(first.at(1).toMap().value("oldLine").toInt(), 2);
    QCOMPARE(first.at(1).toMap().value("newLine").toInt(), 0);
    QCOMPARE(first.at(2).toMap().value("oldLine").toInt(), 0);
    QCOMPARE(first.at(2).toMap().value("newLine").toInt(), 2);
    QCOMPARE(first.at(3).toMap().value("oldLine").toInt(), 3);
    QCOMPARE(first.at(3).toMap().value("newLine").toInt(), 3);
    QCOMPARE(hunks.at(1).toMap().value("oldStart").toInt(), 10);
    QCOMPARE(hunks.at(1).toMap().value("newCount").toInt(), 3);
    QCOMPARE(Lines(hunks.at(1)), (QStringList{"Cten", "Celeven", "Atwelve"}));
    QCOMPARE(Lines(hunks.at(2)), (QStringList{"Dold", "Anew"}));
}

void ChatModelTest::ADeletedLineThatReadsLikeAFileHeaderStaysInTheHunk() {
    const QVariantList hunks =
        ParseUnifiedDiff(QStringLiteral("@@ -1,2 +1,2 @@\n"
                                        " keep\n"
                                        "--- x\n"
                                        "+++ y\n"));
    QCOMPARE(hunks.size(), 1);
    QCOMPARE(Lines(hunks.at(0)), (QStringList{"Ckeep", "D-- x", "A++ y"}));
}

void ChatModelTest::ACountThatIsLeftOutMeansOne() {
    const QVariantList hunks =
        ParseUnifiedDiff(QStringLiteral("@@ -3 +3,2 @@\n-a\n+b\n+c\n"));
    QCOMPARE(hunks.size(), 1);
    QCOMPARE(hunks.at(0).toMap().value("oldCount").toInt(), 1);
    QCOMPARE(hunks.at(0).toMap().value("newCount").toInt(), 2);
    QCOMPARE(Lines(hunks.at(0)), (QStringList{"Da", "Ab", "Ac"}));
}

void ChatModelTest::ATextWithoutHunksGivesNoHunks() {
    QVERIFY(ParseUnifiedDiff(QString()).isEmpty());
    QVERIFY(
        ParseUnifiedDiff(QStringLiteral("Binary files differ\n")).isEmpty());
}

void ChatModelTest::TwoTextsWithSharedEdgesKeepThreeLinesOfContext() {
    const QVariantList hunks = DiffOfTexts(
        QStringLiteral("1\n2\n3\n4\n5\nold\n7\n8\n9\n10\n11\n"),
        QStringLiteral("1\n2\n3\n4\n5\nnew\nnewer\n7\n8\n9\n10\n11\n"));
    QCOMPARE(hunks.size(), 1);
    QCOMPARE(Lines(hunks.at(0)), (QStringList{"C3", "C4", "C5", "Dold", "Anew",
                                              "Anewer", "C7", "C8", "C9"}));
    QCOMPARE(hunks.at(0).toMap().value("oldCount").toInt(), 7);
    QCOMPARE(hunks.at(0).toMap().value("newCount").toInt(), 8);
    // Fewer shared lines than the context: all of them.
    const QVariantList few =
        DiffOfTexts(QStringLiteral("a\nb\nc"), QStringLiteral("a\nB\nc"));
    QCOMPARE(Lines(few.at(0)), (QStringList{"Ca", "Db", "AB", "Cc"}));
}

void ChatModelTest::TwoTextsWithNoSharedLinesAreAllDeletedAndAdded() {
    const QVariantList hunks =
        DiffOfTexts(QStringLiteral("a\nb\n"), QStringLiteral("c\n"));
    QCOMPARE(Lines(hunks.at(0)), (QStringList{"Da", "Db", "Ac"}));
    // All deleted: the new text is gone.
    QCOMPARE(Lines(DiffOfTexts(QStringLiteral("a\n"), QString()).at(0)),
             (QStringList{"Da"}));
}

void ChatModelTest::ATextWithNoOldTextIsAllAdded() {
    // A new or overwritten file: ACP gives no oldText, the model gets none.
    const QVariantList hunks =
        DiffOfTexts(QString(), QStringLiteral("one\ntwo\n\nfour"));
    QCOMPARE(hunks.size(), 1);
    QCOMPARE(Lines(hunks.at(0)), (QStringList{"Aone", "Atwo", "A", "Afour"}));
    QCOMPARE(hunks.at(0).toMap().value("oldCount").toInt(), 0);
    QCOMPARE(hunks.at(0).toMap().value("newCount").toInt(), 4);

    QVariantMap tool = Fixture("claude_tool_call.items.json").at(0).toMap();
    tool["diffs"] =
        QVariantList{QVariantMap{{"path", "new.txt"}, {"newText", "hello\n"}}};
    ChatModel model;
    model.applySnapshot(Snapshot(1, {tool}));
    const QVariantMap diff = Field(model, 0, "diffs").toList().at(0).toMap();
    QCOMPARE(Lines(diff.value("hunks").toList().at(0)),
             (QStringList{"Ahello"}));
}

void ChatModelTest::TextsThatAreTheSameGiveNoHunk() {
    QVERIFY(DiffOfTexts(QStringLiteral("a\nb\n"), QStringLiteral("a\nb\n"))
                .isEmpty());
    QVERIFY(DiffOfTexts(QString(), QString()).isEmpty());
}

void ChatModelTest::ACrlfDiffHasNoCarriageReturns() {
    const QVariantList hunks = ParseUnifiedDiff(
        QStringLiteral("@@ -1,2 +1,2 @@\r\n one\r\n-two\r\n+TWO\r\n"));
    QCOMPARE(hunks.size(), 1);
    QCOMPARE(hunks.at(0).toMap().value("header").toString(), "@@ -1,2 +1,2 @@");
    QCOMPARE(Lines(hunks.at(0)), (QStringList{"Cone", "Dtwo", "ATWO"}));

    const QVariantList texts =
        DiffOfTexts(QStringLiteral("x\r\ny\r\n"), QStringLiteral("x\r\nz\r\n"));
    QCOMPARE(Lines(texts.at(0)), (QStringList{"Cx", "Dy", "Az"}));
}

void ChatModelTest::OnlyTheFinalNewlineChangedStillGivesAHunk() {
    const QVariantList hunks =
        DiffOfTexts(QStringLiteral("a\n"), QStringLiteral("a"));
    QCOMPARE(hunks.size(), 1);
    QCOMPARE(Lines(hunks.at(0)), (QStringList{"Da", "Aa"}));
    QCOMPARE(hunks.at(0).toMap().value("oldCount").toInt(), 1);
    QCOMPARE(hunks.at(0).toMap().value("newCount").toInt(), 1);

    const QVariantList inner =
        DiffOfTexts(QStringLiteral("a\nb\n"), QStringLiteral("a\nb"));
    QCOMPARE(Lines(inner.at(0)), (QStringList{"Ca", "Db", "Ab"}));
}

QTEST_GUILESS_MAIN(ChatModelTest)
#include "chat_model_test.moc"
