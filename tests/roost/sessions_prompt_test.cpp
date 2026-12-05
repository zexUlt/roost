// The prompt of the sessions panel's footer in the shell's window: the search
// (/), the category (c) and the name (e) of the session under the cursor, on
// the US and the Russian layouts. The window, the daemon and the fake `claude`
// are helpers/sessions_window.hpp; the panel and the model are the real ones.

#include <QAccessible>
#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QQmlExtensionPlugin>
#include <QQmlProperty>
#include <QSaveFile>
#include <QSignalSpy>
#include <QTest>

#include "helpers/sessions_window.hpp"
#include "qml_api/theme.hpp"

using namespace roost;
using namespace roost::testing;

// The static plugins of the modules Roost.Api and Roost.Shell, linked into this
// executable.
Q_IMPORT_QML_PLUGIN(Roost_ApiPlugin)
Q_IMPORT_QML_PLUGIN(Roost_ShellPlugin)

namespace {

// The keys of the sessions in the document `sessions`.
QString KeyOf(const QString& id) { return "claude/" + id; }

// The title of ALPHA in the fixture.
const QString ALPHA_TITLE = QStringLiteral("Fix the flaky test");

}  // namespace

class SessionsPromptTest : public SessionsWindow {
    Q_OBJECT

private:
    // The document `sessions` as the daemon finds it at the start, so that the
    // panel reads it with the first list and writes nothing before the case.
    bool Seed(const QJsonObject& document) {
        if (!QDir().mkpath(Dir_->filePath("config"))) {
            return false;
        }
        QJsonObject versioned = document;
        versioned.insert("version", 1);
        QSaveFile file(Dir_->filePath("config/sessions.json"));
        return file.open(QIODevice::WriteOnly) &&
               file.write(QJsonDocument(versioned).toJson()) >= 0 &&
               file.commit();
    }

    void BootWith(const QJsonObject& document, int rows = 4) {
        QVERIFY(Seed(document));
        Boot(rows);
    }

    QQuickItem* Part(const QString& name) {
        return PanelOf(LIST)->findChild<QQuickItem*>(name);
    }

    // A role of the session with the number, whatever the headers.
    QVariant SessionRole(int session, const QByteArray& name) {
        return Role(ViewRow(session), name);
    }

    QString PromptKind() {
        return PanelOf(LIST)->property("promptKind").toString();
    }

    QQuickItem* Field() { return Part("sessionsPromptInput"); }

    // The search field of the head.
    QQuickItem* Search() { return Part("sessionsSearchInput"); }

    QString SearchText() { return Search()->property("text").toString(); }

    // What the field holds.
    QString Typed() { return Field()->property("text").toString(); }

    QString Query() { return List()->property("query").toString(); }

    QString TabNow() { return List()->property("tab").toString(); }

    QString Title() {
        return Part("sessionsTitle")->property("text").toString();
    }

    bool HelpOpen() { return PanelOf(LIST)->property("helpOpen").toBool(); }

    // Typed text, as the keys of the US layout; no native codes.
    void Type(const QByteArray& text) {
        for (const char letter : text) {
            QTest::keyClick(Window(), letter);
        }
    }

    // Moves the cursor down to the session.
    void MoveTo(const QString& id) {
        for (int step = 0; step < 8 && CursorId() != id; ++step) {
            Press(Qt::Key_Down);
        }
        QCOMPARE(CursorId(), id);
    }

    // The Cyrillic letters ф and я of the Russian layout, on the A and Z keys.
    void TypeRussianFYa() {
        PressNative(0x0424, QStringLiteral("ф"), 0x00, 38);
        PressNative(0x042F, QStringLiteral("я"), 0x06, 52);
    }

    // Empties the field, whatever it holds.
    void ClearField() {
        const auto length = Typed().size();
        for (qsizetype i = 0; i < length; ++i) {
            Press(Qt::Key_Backspace);
        }
        QCOMPARE(Typed(), QString());
    }

    QJsonObject StoredSection(const char* name) {
        return StoredDocument().value(name).toObject();
    }

    // The prompt is closed and the list has the keyboard.
    void VerifyPromptClosed() {
        QCOMPARE(PromptKind(), QString());
        QVERIFY(!Part("sessionsPrompt")->isVisible());
        QVERIFY(ListView()->hasActiveFocus());
    }

    // The items below `item` with the object name, by their visual parents:
    // what a Repeater makes is not a QObject child of anything findChildren
    // reaches.
    static void Collect(QQuickItem* item, const QString& name,
                        QList<QQuickItem*>& found) {
        for (QQuickItem* child : item->childItems()) {
            if (child->objectName() == name) {
                found << child;
            }
            Collect(child, name, found);
        }
    }

    // The texts of everything below `item`, in the order of the tree.
    static void Texts(QQuickItem* item, QStringList& found) {
        const QString text = item->property("text").toString();
        if (!text.isEmpty()) {
            found << text;
        }
        for (QQuickItem* child : item->childItems()) {
            Texts(child, found);
        }
    }

private slots:
    void init() { Prepare(); }

    void cleanup() { Teardown(); }

    void TheSearchKeyFiltersLiveEnterKeepsEscClears() {
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(!Part("sessionsPrompt")->isVisible());

        PressListCommand(Qt::Key_Slash);

        // The field of the head, not the prompt of the footer.
        QCOMPARE(PromptKind(), QString());
        QVERIFY(!Part("sessionsPrompt")->isVisible());
        QVERIFY(Search()->hasActiveFocus());
        QVERIFY(!ListView()->hasActiveFocus());
        // The "/" that moved the keyboard is not in the field.
        QCOMPARE(SearchText(), QString());
        QVERIFY(Part("sessionsSearchPlaceholder")->isVisible());

        // Live: the list follows every edit, before any Enter.
        Type("flaky");
        QTRY_COMPARE_WITH_TIMEOUT(Ids(), (QStringList{ALPHA}), TIMEOUT_MS);
        QCOMPARE(Query(), QString("flaky"));
        QCOMPARE(SearchText(), QString("flaky"));
        QVERIFY(!Part("sessionsSearchPlaceholder")->isVisible());
        QTRY_COMPARE_WITH_TIMEOUT(StoredSection("view")
                                      .value("list")
                                      .toObject()
                                      .value("query")
                                      .toString(),
                                  QString("flaky"), TIMEOUT_MS);

        // Enter keeps the query, gives the list the keyboard and opens nothing.
        Press(Qt::Key_Return);
        VerifyPromptClosed();
        QCOMPARE(Query(), QString("flaky"));
        QCOMPARE(Ids(), (QStringList{ALPHA}));
        QVERIFY(SelectedId().isEmpty());

        // Esc in the list clears it.
        Press(Qt::Key_Escape);
        QTRY_COMPARE_WITH_TIMEOUT(Ids(), ORDER, TIMEOUT_MS);
        QCOMPARE(Query(), QString());
        QCOMPARE(SearchText(), QString());
        QVERIFY(Part("sessionsSearchPlaceholder")->isVisible());
        QVERIFY(ListView()->hasActiveFocus());
        // With no query, Esc is not taken by the list.
        QVERIFY(!PressAccepted(Qt::Key_Escape));
    }

    void TheSearchKeyAgainEditsTheQueryAndEscInTheFieldClearsIt() {
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        PressListCommand(Qt::Key_Slash);
        Type("flaky");
        Press(Qt::Key_Return);
        QCOMPARE(Ids(), (QStringList{ALPHA}));

        // The field starts with the query that is.
        PressListCommand(Qt::Key_Slash);
        QVERIFY(Search()->hasActiveFocus());
        QCOMPARE(SearchText(), QString("flaky"));
        Press(Qt::Key_Backspace);
        QTRY_COMPARE_WITH_TIMEOUT(Query(), QString("flak"), TIMEOUT_MS);

        // Esc in the field drops the query and closes it.
        Press(Qt::Key_Escape);
        VerifyPromptClosed();
        QCOMPARE(Query(), QString());
        QTRY_COMPARE_WITH_TIMEOUT(Ids(), ORDER, TIMEOUT_MS);
    }

    // A symbol key is the key of the US layout at its position once a letter
    // has told the layout is Russian (16-keymap.md, "Клавиша"): the key that
    // types "." there is the US slash key, so it opens the search, and Shift+\
    // (which types "/" there) is the US "|" and opens nothing.
    // The search key on the Russian layout is the key of the letter F: Cmd+F
    // on macOS, Ctrl+Shift+F elsewhere; the Cyrillic "а" sits on it.
    void TheSearchKeyOfTheRussianLayoutOpensSearch() {
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }

        // The layout is told by a letter (Meta+о, which the list does not
        // take). Not ControlModifier: that is Cmd on macOS, and Cmd on the J
        // key (0x26) is logs.togglePanel, whose status item this window does
        // not have.
        PressNative(0x041E, QStringLiteral("о"), 0x26, 44, Qt::MetaModifier);
        // kVK_ANSI_F 0x03, KEY_F + 8.
#ifdef Q_OS_MACOS
        constexpr Qt::KeyboardModifiers searchModifiers = Qt::ControlModifier;
#else
        constexpr Qt::KeyboardModifiers searchModifiers =
            Qt::ControlModifier | Qt::ShiftModifier;
#endif
        PressNative(0x0410, QStringLiteral("а"), 0x03, 41, searchModifiers);

        QTRY_VERIFY_WITH_TIMEOUT(Search()->hasActiveFocus(), TIMEOUT_MS);
        QCOMPARE(SearchText(), QString());
    }

    // The keys of the list (Up, Left, Right, Delete) are text keys in
    // the search field (Down hands the keyboard to the list, as before): the
    // cursor does not move, nothing folds, nothing is asked, and Left, Right
    // and Delete edit the text. The Cyrillic letters stay Cyrillic.
    void TheKeysOfTheListInTheSearchFieldEditTheText() {
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        const QStringList kinds = Kinds();
        const QString cursor = CursorId();
        PressListCommand(Qt::Key_Slash);
        QTRY_VERIFY_WITH_TIMEOUT(Search()->hasActiveFocus(), TIMEOUT_MS);

        // Down is the field's own: it hands the keyboard to the list.
        Press(Qt::Key_Up);
        Press(Qt::Key_Left);
        Press(Qt::Key_Right);
        Press(Qt::Key_Delete);
        WAIT_FOR_EFFECTS();
        QVERIFY(Search()->hasActiveFocus());
        QCOMPARE(CursorId(), cursor);
        QCOMPARE(Kinds(), kinds);
        QCOMPARE(SearchText(), QString());
        QVERIFY(StoredDocument().value("folded").toArray().isEmpty());
        QVERIFY(!PanelOf(LIST)
                     ->findChild<QObject*>("sessionsQuestionDialog")
                     ->property("visible")
                     .toBool());

        // "ф", "я" and "x", the caret one to the left, "z" typed, the
        // character after the caret deleted: "фяzx" becomes "фяz".
        TypeRussianFYa();
        Type("x");
        Press(Qt::Key_Left);
        Type("z");
        Press(Qt::Key_Left);
        Press(Qt::Key_Right);
        QTRY_COMPARE_WITH_TIMEOUT(SearchText(), QStringLiteral("фяzx"),
                                  TIMEOUT_MS);
        Press(Qt::Key_Delete);
        QTRY_COMPARE_WITH_TIMEOUT(SearchText(), QStringLiteral("фяz"),
                                  TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Query(), QStringLiteral("фяz"), TIMEOUT_MS);
        QCOMPARE(TabNow(), QString("all"));
        QCOMPARE(Title(), QString("Sessions"));
        QVERIFY(Search()->hasActiveFocus());
        QVERIFY(!HelpOpen());

        // Nothing matches; what was typed goes away with the query, and the
        // list is as it was.
        Press(Qt::Key_Escape);
        VerifyPromptClosed();
        QTRY_COMPARE_WITH_TIMEOUT(Kinds(), kinds, TIMEOUT_MS);
        QCOMPARE(TabNow(), QString("all"));
    }

    // The field of the prompt is a field of the form: a frame of `line` with
    // the height of FormField (38), and the ring of `focus` replaces the frame
    // while it has the keyboard.
    void ThePromptFieldHasAFrameThatTurnsIntoTheRing() {
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        PressListCommand(Qt::Key_C);
        QCOMPARE(PromptKind(), QString("category"));
        QTRY_VERIFY_WITH_TIMEOUT(Field()->hasActiveFocus(), TIMEOUT_MS);
        const Theme* theme = Singleton_->theme();
        QQuickItem* frame = Part("sessionsPromptFrame");
        QVERIFY(frame != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(frame->isVisible(), TIMEOUT_MS);
        QCOMPARE(frame->height(), 38.0);
        QCOMPARE(QQmlProperty(frame, "border.width").read().toInt(),
                 theme->cursorRingWidth());
        QCOMPARE(QQmlProperty(frame, "border.color").read().value<QColor>(),
                 theme->focus());
        // The label starts inside the frame, 12 from its edge, and the input
        // ends 12 before the other one.
        QQuickItem* label = Part("sessionsPromptLabel");
        QVERIFY(label != nullptr);
        QCOMPARE(label->mapToItem(frame, QPointF(0, 0)).x(), 12.0);
        QCOMPARE(frame->width() - Field()->mapToItem(frame, QPointF(0, 0)).x() -
                     Field()->width(),
                 12.0);
    }

    // The field of the prompt is named by the label in front of it.
    void ThePromptFieldIsNamedByItsLabel() {
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        PressListCommand(Qt::Key_C);
        QCOMPARE(PromptKind(), QString("category"));
        QTRY_VERIFY_WITH_TIMEOUT(Field()->hasActiveFocus(), TIMEOUT_MS);

        QAccessibleInterface* accessible =
            QAccessible::queryAccessibleInterface(Field());
        QVERIFY(accessible != nullptr);
        const QString label =
            Part("sessionsPromptLabel")->property("text").toString();
        QVERIFY(!label.isEmpty());
        QCOMPARE(accessible->text(QAccessible::Name), label);
    }

    // The same in the category prompt: the keys of the list edit its text, and
    // Enter is the prompt's: it opens nothing on the list.
    void TheKeysOfTheListInThePromptEditTheText() {
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        const QStringList kinds = Kinds();
        QCOMPARE(Cursor(), 0);

        // The category prompt, so that the typed text is not a query that
        // hides the rows.
        PressListCommand(Qt::Key_C);
        QCOMPARE(PromptKind(), QString("category"));
        QTRY_VERIFY_WITH_TIMEOUT(Field()->hasActiveFocus(), TIMEOUT_MS);
        ClearField();

        Press(Qt::Key_Down);
        Press(Qt::Key_Up);
        Press(Qt::Key_Left);
        Press(Qt::Key_Right);
        Press(Qt::Key_Delete);
        TypeRussianFYa();
        Type("x");
        Press(Qt::Key_Left);
        Type("z");
        Press(Qt::Key_Left);
        Press(Qt::Key_Right);
        QTRY_COMPARE_WITH_TIMEOUT(Typed(), QStringLiteral("фяzx"), TIMEOUT_MS);
        Press(Qt::Key_Delete);
        const QString expected = QStringLiteral("фяz");
        QTRY_COMPARE_WITH_TIMEOUT(Typed(), expected, TIMEOUT_MS);

        WAIT_FOR_EFFECTS();
        QCOMPARE(Cursor(), 0);
        QCOMPARE(TabNow(), QString("all"));
        QCOMPARE(Title(), QString("Sessions"));
        QVERIFY(!HelpOpen());
        QCOMPARE(Kinds(), kinds);
        QCOMPARE(PromptKind(), QString("category"));
        QVERIFY(Field()->hasActiveFocus());

        // Enter on the field is the prompt's: it opens nothing on the list.
        QSignalSpy activated(PanelOf(LIST), SIGNAL(activated()));
        QSignalSpy selected(PanelOf(LIST), SIGNAL(selectedChanged()));
        Press(Qt::Key_Return);
        VerifyPromptClosed();
        QCOMPARE(activated.count(), 0);
        QCOMPARE(selected.count(), 0);
        QVERIFY(SelectedId().isEmpty());

        // The category is the exact text, Cyrillic kept.
        QTRY_COMPARE_WITH_TIMEOUT(
            StoredSection("categories").value(KeyOf(ALPHA)).toString(),
            expected, TIMEOUT_MS);
    }

    void CSetsAndClearsACategory() {
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        QCOMPARE(Role(0, "category").toString(), QString());

        PressListCommand(Qt::Key_C);
        QCOMPARE(PromptKind(), QString("category"));
        QVERIFY(Field()->hasActiveFocus());
        QCOMPARE(Typed(), QString());
        Type("Ops");
        Press(Qt::Key_Return);

        VerifyPromptClosed();
        // ALPHA is under a header "Ops" now, the others are uncategorized.
        QTRY_COMPARE_WITH_TIMEOUT(Role(0, "kind").toString(), QString("header"),
                                  TIMEOUT_MS);
        QCOMPARE(Role(0, "category").toString(), QString("Ops"));
        QCOMPARE(Role(1, "id").toString(), ALPHA);
        QTRY_COMPARE_WITH_TIMEOUT(
            StoredSection("categories").value(KeyOf(ALPHA)).toString(),
            QString("Ops"), TIMEOUT_MS);

        // The field starts with the category; emptied, Enter clears it.
        QTRY_COMPARE_WITH_TIMEOUT(CursorId(), ALPHA, TIMEOUT_MS);
        PressListCommand(Qt::Key_C);
        QCOMPARE(Typed(), QString("Ops"));
        ClearField();
        Press(Qt::Key_Return);

        VerifyPromptClosed();
        QTRY_COMPARE_WITH_TIMEOUT(Kinds().count("header"), 1, TIMEOUT_MS);
        QCOMPARE(Role(0, "category").toString(), QString());
        QTRY_VERIFY_WITH_TIMEOUT(
            !StoredSection("categories").contains(KeyOf(ALPHA)), TIMEOUT_MS);
    }

    void CPicksAKnownCategoryByNumber() {
        FailOnWarnings();
        // Known: Dev, Ops, in that order.
        BootWith(
            QJsonObject{{"categories", QJsonObject{{KeyOf(BETA), "Ops"},
                                                   {KeyOf(DELTA), "Dev"}}}});
        if (QTest::currentTestFailed()) {
            return;
        }
        QCOMPARE(List()->property("knownCategories").toStringList(),
                 (QStringList{"Dev", "Ops"}));
        // ALPHA is the first uncategorized one.
        MoveTo(ALPHA);

        PressListCommand(Qt::Key_C);
        QCOMPARE(PromptKind(), QString("category"));
        QVERIFY(Part("sessionsPromptHint")->isVisible());
        QCOMPARE(Part("sessionsPromptHint")->property("text").toString(),
                 QString("1 Dev   2 Ops"));
        Press(Qt::Key_2);

        VerifyPromptClosed();
        QTRY_COMPARE_WITH_TIMEOUT(
            StoredSection("categories").value(KeyOf(ALPHA)).toString(),
            QString("Ops"), TIMEOUT_MS);
        QCOMPARE(Query(), QString());
    }

    void ADigitInsideANameIsText() {
        FailOnWarnings();
        // Two categories are known: 2 picks one, but not after a letter.
        BootWith(
            QJsonObject{{"categories", QJsonObject{{KeyOf(BETA), "Ops"},
                                                   {KeyOf(DELTA), "Dev"}}}});
        if (QTest::currentTestFailed()) {
            return;
        }
        MoveTo(ALPHA);

        // A digit after a letter is text, so is one that picks nothing.
        PressListCommand(Qt::Key_C);
        Type("v2");
        QCOMPARE(Typed(), QString("v2"));
        Press(Qt::Key_Return);
        VerifyPromptClosed();
        QTRY_COMPARE_WITH_TIMEOUT(
            StoredSection("categories").value(KeyOf(ALPHA)).toString(),
            QString("v2"), TIMEOUT_MS);

        // Three categories are known now (Dev, Ops, v2), so 4 is a digit, not
        // a pick.
        QTRY_COMPARE_WITH_TIMEOUT(CursorId(), ALPHA, TIMEOUT_MS);
        PressListCommand(Qt::Key_C);
        ClearField();
        Press(Qt::Key_4);
        QCOMPARE(Typed(), QString("4"));
        Press(Qt::Key_Escape);
        VerifyPromptClosed();
    }

    void ERenamesAndEmptyRestores() {
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        QCOMPARE(SessionRole(0, "title").toString(), ALPHA_TITLE);

        PressListCommand(Qt::Key_E);
        QCOMPARE(PromptKind(), QString("rename"));
        QVERIFY(Field()->hasActiveFocus());
        QCOMPARE(Typed(), ALPHA_TITLE);
        ClearField();
        Type("Renamed");
        Press(Qt::Key_Return);

        VerifyPromptClosed();
        QTRY_COMPARE_WITH_TIMEOUT(SessionRole(0, "title").toString(),
                                  QString("Renamed"), TIMEOUT_MS);
        QCOMPARE(SessionRole(0, "agentTitle").toString(), ALPHA_TITLE);
        QTRY_COMPARE_WITH_TIMEOUT(
            StoredSection("names").value(KeyOf(ALPHA)).toString(),
            QString("Renamed"), TIMEOUT_MS);

        // The field starts with the name; an empty one restores the agent's.
        PressListCommand(Qt::Key_E);
        QCOMPARE(Typed(), QString("Renamed"));
        ClearField();
        Press(Qt::Key_Return);

        VerifyPromptClosed();
        QTRY_COMPARE_WITH_TIMEOUT(SessionRole(0, "title").toString(),
                                  ALPHA_TITLE, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!StoredSection("names").contains(KeyOf(ALPHA)),
                                 TIMEOUT_MS);
    }

    void CAndEOnAHeaderDoNothing() {
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        // Left folds the uncategorized: the cursor is on its header.
        Press(Qt::Key_Left);
        QTRY_COMPARE_WITH_TIMEOUT(Cursor(), ON_HEADER, TIMEOUT_MS);

        PressListCommand(Qt::Key_C);
        VerifyPromptClosed();
        PressListCommand(Qt::Key_E);
        VerifyPromptClosed();

        // The keys were taken, not left to a field: the list is as it was and
        // a list key still works.
        QCOMPARE(Kinds(), (QStringList{"header"}));
        Press(Qt::Key_Right);
        QTRY_VERIFY_WITH_TIMEOUT(Kinds().size() > 1, TIMEOUT_MS);
        QVERIFY(StoredSection("categories").isEmpty());
        QVERIFY(StoredSection("names").isEmpty());
    }

    void EscCancelsWithoutChange() {
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        const QStringList kinds = Kinds();

        PressListCommand(Qt::Key_C);
        Type("Ops");
        Press(Qt::Key_Escape);
        VerifyPromptClosed();
        QCOMPARE(Kinds(), kinds);

        PressListCommand(Qt::Key_E);
        ClearField();
        Type("Other");
        Press(Qt::Key_Escape);
        VerifyPromptClosed();
        QCOMPARE(SessionRole(0, "title").toString(), ALPHA_TITLE);

        // Nothing was written for either.
        WaitForThePanelToStopWriting();
        QVERIFY(StoredSection("categories").isEmpty());
        QVERIFY(StoredSection("names").isEmpty());
        // The keyboard is back on the list: j moves.
        PressListCommand(Qt::Key_J);
        QCOMPARE(Cursor(), 1);
    }

    void ThePromptKeepsItsTargetAcrossAPoll() {
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        PressListCommand(Qt::Key_C);
        QCOMPARE(CursorId(), ALPHA);
        Type("Ops");

        // A poll takes the session under the cursor away while the user types:
        // the cursor moves to another one, the target of the prompt does not.
        QVERIFY(ListWithout({ALPHA}));
        QTRY_COMPARE_WITH_TIMEOUT(Count(), 3, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(CursorId() != ALPHA, TIMEOUT_MS);
        const QString under = CursorId();
        QCOMPARE(PromptKind(), QString("category"));

        Press(Qt::Key_Return);

        VerifyPromptClosed();
        QTRY_COMPARE_WITH_TIMEOUT(
            StoredSection("categories").value(KeyOf(ALPHA)).toString(),
            QString("Ops"), TIMEOUT_MS);
        // What the cursor stands on now got nothing.
        QVERIFY(!StoredSection("categories").contains(KeyOf(under)));
        QCOMPARE(Role(0, "category").toString(), QString());
    }

    void ModifiedAndShiftedKeysDoNotOpenThePrompt() {
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }

        // Shift+c and Shift+e are other letters; Ctrl, Alt and a held key are
        // not list keys.
        Press(Qt::Key_C, Qt::ShiftModifier);
        Press(Qt::Key_E, Qt::ShiftModifier);
        Press(Qt::Key_C, CONTROL_KEY);
        Press(Qt::Key_E, Qt::AltModifier);
        Press(Qt::Key_Slash, CONTROL_KEY);
        Press(Qt::Key_Slash, Qt::AltModifier);
        PressRepeated(Qt::Key_C, Qt::NoModifier, QStringLiteral("c"));
        PressRepeated(Qt::Key_E, Qt::NoModifier, QStringLiteral("e"));
        PressRepeated(Qt::Key_Slash, Qt::NoModifier, QStringLiteral("/"));

        VerifyPromptClosed();
    }

    void TheHelpTakesTheSearchKeyAndListsThePromptCommands() {
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        PressListCommand(Qt::Key_Question);
        QTRY_VERIFY_WITH_TIMEOUT(HelpOpen(), TIMEOUT_MS);

        // The help takes every key: no prompt behind it.
        PressListCommand(Qt::Key_Slash);
        PressListCommand(Qt::Key_C);
        PressListCommand(Qt::Key_E);
        QCOMPARE(PromptKind(), QString());
        QVERIFY(HelpOpen());

        QStringList texts;
        Texts(Part("sessionsHelp"), texts);
        const QString help = texts.join('\n');
        QVERIFY2(help.contains(QRegularExpression(
                     "(^|\n)(Cmd\\+F|Ctrl\\+Shift\\+F) {3}search")),
                 qPrintable(help));
        QVERIFY2(help.contains(QRegularExpression("\npalette {3}category")),
                 qPrintable(help));
        QVERIFY2(help.contains(QRegularExpression("\npalette {3}rename")),
                 qPrintable(help));
    }

    void TabInTheFieldDoesNothing() {
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        PressListCommand(Qt::Key_C);
        Type("Ops");

        QVERIFY(PressAccepted(Qt::Key_Tab));
        QVERIFY(PressAccepted(Qt::Key_Backtab, Qt::ShiftModifier));
        WAIT_FOR_EFFECTS();

        QCOMPARE(PromptKind(), QString("category"));
        QVERIFY(Field()->hasActiveFocus());
        QCOMPARE(Typed(), QString("Ops"));

        Press(Qt::Key_Return);
        VerifyPromptClosed();
        QTRY_COMPARE_WITH_TIMEOUT(
            StoredSection("categories").value(KeyOf(ALPHA)).toString(),
            QString("Ops"), TIMEOUT_MS);
    }

    void ACyrillicNameStaysCyrillic() {
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        PressListCommand(Qt::Key_E);
        QCOMPARE(PromptKind(), QString("rename"));
        ClearField();
        TypeRussianFYa();
        Press(Qt::Key_Return);

        VerifyPromptClosed();
        const QString name = QStringLiteral("фя");
        QTRY_COMPARE_WITH_TIMEOUT(SessionRole(0, "title").toString(), name,
                                  TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(
            StoredSection("names").value(KeyOf(ALPHA)).toString(), name,
            TIMEOUT_MS);
    }

    void ATapOnTheListEndsThePrompt() {
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        // A tap on a tab takes the keyboard to the list and opens nothing.
        const auto tapTab = [&](int index) {
            QList<QQuickItem*> tabs;
            Collect(Part("sessionsHead"), "sessionsTab", tabs);
            QVERIFY(tabs.size() > index);
            QQuickItem* tab = tabs[index];
            QTest::mouseClick(
                Window(), Qt::LeftButton, Qt::NoModifier,
                tab->mapToScene(QPointF(tab->width() / 2, tab->height() / 2))
                    .toPoint());
        };

        // A name that is half typed is dropped.
        PressListCommand(Qt::Key_E);
        ClearField();
        Type("Half");
        tapTab(1);
        QTRY_VERIFY_WITH_TIMEOUT(PromptKind().isEmpty(), TIMEOUT_MS);
        QVERIFY(ListView()->hasActiveFocus());
        QCOMPARE(SessionRole(0, "title").toString(), ALPHA_TITLE);
        WaitForThePanelToStopWriting();
        QVERIFY(StoredSection("names").isEmpty());

        // A search keeps its query.
        PressListCommand(Qt::Key_Slash);
        Type("flaky");
        QTRY_COMPARE_WITH_TIMEOUT(Ids(), (QStringList{ALPHA}), TIMEOUT_MS);
        tapTab(0);
        QTRY_VERIFY_WITH_TIMEOUT(ListView()->hasActiveFocus(), TIMEOUT_MS);
        QCOMPARE(SearchText(), QString("flaky"));
        QCOMPARE(Query(), QString("flaky"));
        QCOMPARE(Ids(), (QStringList{ALPHA}));
    }
};

QTEST_MAIN(SessionsPromptTest)
#include "sessions_prompt_test.moc"
