// The keys of the sessions list as commands of the plugins `sessions` and
// `claude`: what each default key does (Down, Up, the search key, Left, Right,
// the archive key and the remove and respawn keys of the window), what the
// palette and the keymap table show for them, that no letter is a key of the
// list, a key moved by keymap.json, the same commands run from the palette with
// the keyboard in the list or in a terminal, and the keys without a modifier
// typed into the fields of the list. The window, the daemon and
// the fake `claude` are helpers/sessions_window.hpp, with a fake `claude` that
// records what it is asked to do; the keys are real presses of the window
// through the keymap table of roostd. HOME is a temporary directory, and no
// real `claude` runs.

#include <QAbstractItemModel>
#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QQmlExtensionPlugin>
#include <QSaveFile>
#include <QTest>

#include <optional>
#include <tuple>

#include "helpers/layout_window.hpp"
#include "helpers/scoped_env.hpp"

using namespace roost;
using namespace roost::testing;

// The static plugins of the modules Roost.Api and Roost.Shell, linked into this
// executable.
Q_IMPORT_QML_PLUGIN(Roost_ApiPlugin)
Q_IMPORT_QML_PLUGIN(Roost_ShellPlugin)

namespace {

// A fake `claude` that lists the sessions of the fixture, attaches the fake TUI
// and records `stop`, `rm` and `respawn` as "<verb> <id>" in `commands`.
constexpr const char* RECORDING_CLAUDE = R"sh(#!/bin/sh
dir=$(dirname "$0")
case "$1" in
agents)
  mkdir -p "$dir/work/alpha" "$dir/work/beta" "$dir/work/gamma" "$dir/work/delta" "$dir/work/other"
  sed 's|"/work/|"'"$dir"'/work/|g' "$dir/agents.json"
  ;;
attach)
  echo "$2" >> "$dir/calls"
  echo $$ > "$dir/attach-$2.pid"
  cd / && FAKE_TUI_GREETING=$2 exec "$dir/fake_tui"
  ;;
stop|rm|respawn)
  echo "$1 $2" >> "$dir/commands"
  ;;
*) exit 2 ;;
esac
)sh";

QString KeyOf(const QString& id) { return "claude/" + id; }

const QString ALPHA_TITLE = QStringLiteral("Fix the flaky test");
const QString BETA_TITLE = QStringLiteral("Review the PR");

// Qt's Control is Command on macOS: Respawn is Cmd+R there and Ctrl+Shift+R
// elsewhere.
#ifdef Q_OS_MACOS
constexpr Qt::KeyboardModifiers RESPAWN_MODIFIERS = Qt::ControlModifier;
#else
constexpr Qt::KeyboardModifiers RESPAWN_MODIFIERS =
    Qt::ControlModifier | Qt::ShiftModifier;
#endif
// The remove key of the window: Cmd+Shift+Backspace on macOS, Ctrl+Shift+Delete
// elsewhere.
#ifdef Q_OS_MACOS
constexpr Qt::Key REMOVE_KEY = Qt::Key_Backspace;
#else
constexpr Qt::Key REMOVE_KEY = Qt::Key_Delete;
#endif
constexpr Qt::KeyboardModifiers REMOVE_MODIFIERS =
    Qt::ControlModifier | Qt::ShiftModifier;
// The key of a new session: Cmd+N on macOS, Ctrl+Shift+N elsewhere.
#ifdef Q_OS_MACOS
constexpr Qt::KeyboardModifiers NEW_MODIFIERS = Qt::ControlModifier;
#else
constexpr Qt::KeyboardModifiers NEW_MODIFIERS =
    Qt::ControlModifier | Qt::ShiftModifier;
#endif
// The search key of the list: Cmd+F on macOS, Ctrl+Shift+F elsewhere.
#ifdef Q_OS_MACOS
constexpr Qt::KeyboardModifiers SEARCH_MODIFIERS = Qt::ControlModifier;
#else
constexpr Qt::KeyboardModifiers SEARCH_MODIFIERS =
    Qt::ControlModifier | Qt::ShiftModifier;
#endif
// The archive key of the list: Cmd+Backspace on macOS, Delete elsewhere.
#ifdef Q_OS_MACOS
constexpr Qt::Key ARCHIVE_KEY = Qt::Key_Backspace;
constexpr Qt::KeyboardModifiers ARCHIVE_MODIFIERS = Qt::ControlModifier;
#else
constexpr Qt::Key ARCHIVE_KEY = Qt::Key_Delete;
constexpr Qt::KeyboardModifiers ARCHIVE_MODIFIERS = Qt::NoModifier;
#endif
// The keys of the table, as the table writes them on this platform.
#ifdef Q_OS_MACOS
const QString SEARCH_TEXT = QStringLiteral("Cmd+F");
const QString ARCHIVE_TEXT = QStringLiteral("Cmd+Backspace");
const QString REMOVE_TEXT = QStringLiteral("Cmd+Shift+Backspace");
const QString RESPAWN_TEXT = QStringLiteral("Cmd+R");
const QString FAVORITE_TEXT = QStringLiteral("Cmd+Shift+S");
#else
const QString SEARCH_TEXT = QStringLiteral("Ctrl+Shift+F");
const QString ARCHIVE_TEXT = QStringLiteral("Delete");
const QString REMOVE_TEXT = QStringLiteral("Ctrl+Shift+Delete");
const QString RESPAWN_TEXT = QStringLiteral("Ctrl+Shift+R");
const QString FAVORITE_TEXT = QStringLiteral("Ctrl+Shift+S");
#endif
constexpr Qt::KeyboardModifiers PALETTE_MODIFIERS =
    Qt::ControlModifier | Qt::ShiftModifier;

constexpr int LIST_WIDTH = 320;

}  // namespace

class SessionsListKeysTest : public LayoutWindow {
    Q_OBJECT

private:
    std::optional<ScopedEnv> Home_;

    QString BinPath(const QString& name) const {
        return Dir_->filePath("bin/" + name);
    }

    QStringList Commands() const {
        return QString::fromUtf8(ReadFile(BinPath("commands")))
            .split('\n', Qt::SkipEmptyParts);
    }

    bool WriteConfig(const QString& name, const QByteArray& content) const {
        if (!QDir().mkpath(Dir_->filePath("config"))) {
            return false;
        }
        QSaveFile file(Dir_->filePath("config/" + name));
        return file.open(QIODevice::WriteOnly) && file.write(content) >= 0 &&
               file.commit();
    }

    // The document `sessions` as the daemon finds it: BETA and DELTA in the
    // category Ops when `categories`, and the keys of `more` (names, archived).
    bool SeedDocument(bool categories, QJsonObject more) const {
        more.insert("version", 1);
        if (categories) {
            more.insert("categories", QJsonObject{{KeyOf(BETA), "Ops"},
                                                  {KeyOf(DELTA), "Ops"}});
        }
        return WriteConfig("sessions.json", QJsonDocument(more).toJson());
    }

    // Whether the table of the window has `key` for `command` with `when`.
    bool TableHas(const QString& key, const QString& command,
                  const QString& when = QStringLiteral("sessions.list")) {
        for (const QJsonValue& entry :
             Api_->Keymap().Table().value("bindings").toArray()) {
            const QJsonObject binding = entry.toObject();
            if (binding.value("key").toString() == key &&
                binding.value("command").toString() == command &&
                binding.value("when").toString() == when) {
                return true;
            }
        }
        return false;
    }

    // The rows are made by the view, so the field of a row is found by the
    // visual tree, not as a child of the panel.
    QQuickItem* Part(const QString& name) {
        if (auto* const item = PanelOf(LIST)->findChild<QQuickItem*>(name)) {
            return item;
        }
        QQuickItem* first = nullptr;
        for (QQuickItem* const item : ItemsNamed(name)) {
            if (item->isVisible()) {
                return item;
            }
            first = first != nullptr ? first : item;
        }
        return first;
    }

    QString TextOf(const QString& name) {
        return Part(name)->property("text").toString();
    }

    bool Asking() {
        const QObject* const dialog =
            PanelOf(LIST)->findChild<QObject*>("sessionsQuestionDialog");
        return dialog != nullptr && dialog->property("visible").toBool();
    }

    bool HasTheKeyboard(const QString& part) {
        const QQuickItem* const item = Part(part);
        return item != nullptr && Window()->activeFocusItem() == item;
    }

    bool HelpOpen() { return PanelOf(LIST)->property("helpOpen").toBool(); }

    // Typed text, as the keys of the US layout.
    void Type(const QByteArray& text) {
        for (const char letter : text) {
            QTest::keyClick(Window(), letter);
        }
    }

    QString PromptKind() {
        return PanelOf(LIST)->property("promptKind").toString();
    }

    QString TabNow() { return List()->property("tab").toString(); }

    int ListWidth() { return static_cast<int>(Slot(LIST)->width()); }

    QJsonObject StoredView() {
        return StoredDocument()
            .value("view")
            .toObject()
            .value("list")
            .toObject();
    }

    // Moves the cursor down to the session.
    void MoveTo(const QString& id) {
        for (int step = 0; step < 8 && CursorId() != id; ++step) {
            Press(Qt::Key_Down);
        }
        QCOMPARE(CursorId(), id);
    }

    void GiveTheTerminalTheKeyboard() {
        Terminal()->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(Terminal()->hasActiveFocus(), TIMEOUT_MS);
    }

    void GiveTheListTheKeyboard() {
        ListView()->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(ListView()->hasActiveFocus(), TIMEOUT_MS);
    }

    // The list shows the first session in the terminal and has the cursor on
    // the second; the keyboard is in the terminal.
    void ShowAlphaWithTheCursorOnBeta() {
        OpenRow(0);
        if (QTest::currentTestFailed()) {
            return;
        }
        BackToList();
        if (QTest::currentTestFailed()) {
            return;
        }
        Press(Qt::Key_Down);
        QTRY_COMPARE_WITH_TIMEOUT(CursorId(), BETA, TIMEOUT_MS);
        GiveTheTerminalTheKeyboard();
    }

    // Tab from Cancel to the main button and Space on it: the answer yes.
    void AnswerYes() {
        QTRY_VERIFY_WITH_TIMEOUT(Asking(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(HasTheKeyboard("sessionsQuestionCancel"),
                                 TIMEOUT_MS);
        Press(Qt::Key_Tab);
        QTRY_VERIFY_WITH_TIMEOUT(HasTheKeyboard("sessionsQuestionButton"),
                                 TIMEOUT_MS);
        Press(Qt::Key_Space);
        QTRY_VERIFY_WITH_TIMEOUT(!Asking(), TIMEOUT_MS);
    }

    // A command of the list's way (with args), which reaches the fake claude
    // after everything that was sent before it: the daemon takes the requests
    // in order. What the commands file holds then is all that was sent.
    void Barrier() {
        const QFuture<rpc::Result> ran = Api_->Commands().Run(
            "claude.stop", QJsonObject{{"session", GAMMA}});
        QTRY_VERIFY_WITH_TIMEOUT(ran.isFinished(), TIMEOUT_MS);
        QVERIFY(ran.result().has_value());
        QTRY_COMPARE_WITH_TIMEOUT(Commands().last(), QString("stop " + GAMMA),
                                  TIMEOUT_MS);
    }

    // `categories`: BETA and DELTA are in the category Ops (the list shows it
    // first, and the cursor starts in it).
    // `more`: other keys of the document, see SeedDocument.
    void Start(bool categories = false, const QJsonObject& more = {},
               int rows = 4) {
        FailOnWarnings();
        if (categories || !more.isEmpty()) {
            QVERIFY(SeedDocument(categories, more));
        }
        Boot(rows, RECORDING_CLAUDE);
    }

    QObject* PaletteOf() {
        return Root()->findChild<QObject*>("commandPalette");
    }

    QAbstractItemModel* PaletteModel() {
        return Root()->findChild<QAbstractItemModel*>("paletteModel");
    }

    // The cell of the palette's row of the command; null variant without one.
    QVariant PaletteCell(const QString& command, const char* role) {
        QAbstractItemModel* const model = PaletteModel();
        if (model == nullptr) {
            return {};
        }
        const QHash<int, QByteArray> names = model->roleNames();
        for (int row = 0; row < model->rowCount(); ++row) {
            const QModelIndex index = model->index(row, 0);
            if (model->data(index, names.key("commandId", -1)).toString() ==
                command) {
                return model->data(index, names.key(role, -1));
            }
        }
        return {};
    }

    void OpenPalette() {
        Press(Qt::Key_P, PALETTE_MODIFIERS);
        QTRY_VERIFY_WITH_TIMEOUT(
            PaletteOf() != nullptr && PaletteOf()->property("visible").toBool(),
            TIMEOUT_MS);  // The letters of the command go to the field: it has
                          // the keyboard.
        QQuickItem* const field =
            PaletteOf()->findChild<QQuickItem*>("paletteField");
        QVERIFY(field != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(field->hasActiveFocus(), TIMEOUT_MS);
    }

    // The palette opened by its key, the id typed, Enter on the row: the
    // command runs after the palette is closed.
    void RunFromThePalette(const QString& command) {
        OpenPalette();
        if (QTest::currentTestFailed()) {
            return;
        }
        for (const QChar letter : command) {
            QTest::keyClick(Window(), letter.toLatin1());
        }
        QAbstractItemModel* const model = PaletteModel();
        QVERIFY(model != nullptr);
        const QHash<int, QByteArray> names = model->roleNames();
        const auto current = [&] {
            return model
                ->data(model->index(PaletteOf()->property("currentRow").toInt(),
                                    0),
                       names.key("commandId", -1))
                .toString();
        };
        // The id typed is the first match, but a longer id that holds it may
        // rank above it (`sessions.toggleArchive` for `sessions.archive`): Down
        // to the row of the command.
        std::ignore =
            QTest::qWaitFor([&] { return current() == command; }, 500);
        for (int step = 0; step < 5 && current() != command; ++step) {
            Press(Qt::Key_Down);
        }
        QTRY_COMPARE_WITH_TIMEOUT(current(), command, TIMEOUT_MS);
        Press(Qt::Key_Return);
        if (command == "sessions.search") {
            // The command is the palette itself, on the sessions: it closes
            // and opens again, with the commands mode gone.
            QTRY_VERIFY_WITH_TIMEOUT(
                PaletteOf()->property("visible").toBool() &&
                    !PaletteOf()->property("commandMode").toBool(),
                TIMEOUT_MS);
            return;
        }
        QTRY_VERIFY_WITH_TIMEOUT(!PaletteOf()->property("visible").toBool(),
                                 TIMEOUT_MS);
    }

    bool StripHas(const QString& part) {
        const QStringList shown =
            Root()->property("shownProblems").toStringList();
        for (const QString& line : shown) {
            if (line.contains(part)) {
                return true;
            }
        }
        return false;
    }

    static LayoutNode TerminalOnly() {
        LayoutNode terminal;
        terminal.Instance = "terminal";
        terminal.Panel = TERMINAL;
        return terminal;
    }

    // The item of the row of the session with the object name; null without
    // one. The delegates are made by a view: findChild does not reach them.
    QQuickItem* InRow(int session, const QString& name) {
        QQuickItem* const row = RowItem(session);
        for (QQuickItem* const item : ItemsNamed(name)) {
            if (row != nullptr && row->isAncestorOf(item)) {
                return item;
            }
        }
        return nullptr;
    }

    bool ButtonsShown(int session) {
        QQuickItem* const buttons = InRow(session, "sessionActions");
        return buttons != nullptr && buttons->isVisible();
    }

    QPoint CentreOf(QQuickItem* item) {
        return item->mapToScene(QPointF(item->width() / 2, item->height() / 2))
            .toPoint();
    }

    // The mouse over the row, then the wait until the row shows its buttons.
    void HoverRow(int session) {
        // A move to where the last one ended is no event for a new window.
        LeaveTheList();
        QTest::mouseMove(Window(), CentreOf(RowItem(session)));
        QTRY_VERIFY_WITH_TIMEOUT(ButtonsShown(session), TIMEOUT_MS);
    }

    // The mouse right of the list (it is LIST_WIDTH wide): over no row.
    void LeaveTheList() {
        QTest::mouseMove(Window(), QPoint(LIST_WIDTH + 100, 100));
    }

    void ClickItem(QQuickItem* item) {
        QVERIFY(item != nullptr);
        QTest::mouseClick(Window(), Qt::LeftButton, Qt::NoModifier,
                          CentreOf(item));
    }

private slots:
    void init() {
        ConnectedAfterPlugins_ = false;
        ConnectedAfterPanels_ = false;
        Prepare();
        QVERIFY(QDir().mkpath(Dir_->filePath("home")));
        Home_.emplace("HOME", Dir_->filePath("home").toUtf8());
    }

    void cleanup() {
        Teardown();
        Home_.reset();
    }

    // One case for each default key of the list: a real press, and what it
    // does. Each fails without its binding in the manifest.
    void EveryKeyOfTheListActs_data() {
        QTest::addColumn<QString>("name");
        QTest::addColumn<QString>("key");
        QTest::addColumn<QString>("command");
        QTest::addColumn<QString>("when");
        const struct {
            const char* Name;
            QString Key;
            const char* Command;
            const char* When;
        } rows[] = {
            {"Down", "Down", "sessions.next", "sessions.list"},
            {"Up", "Up", "sessions.previous", "sessions.list"},
            {"Search", SEARCH_TEXT, "sessions.search", "sessions.list"},
            {"Left", "Left", "sessions.foldCategory", "sessions.list"},
            {"Right", "Right", "sessions.unfoldCategory", "sessions.list"},
            {"Archive", ARCHIVE_TEXT, "sessions.archive", "sessions.list"},
            {"Remove", REMOVE_TEXT, "claude.remove", ""},
            {"Respawn", RESPAWN_TEXT, "claude.respawn", ""},
        };
        for (const auto& row : rows) {
            QTest::newRow(row.Name) << QString::fromLatin1(row.Name) << row.Key
                                    << QString::fromLatin1(row.Command)
                                    << QString::fromLatin1(row.When);
        }
    }

    void EveryKeyOfTheListActs() {
        QFETCH(QString, name);
        QFETCH(QString, key);
        QFETCH(QString, command);
        QFETCH(QString, when);
        Start(name == "Left" || name == "Right");
        if (QTest::currentTestFailed()) {
            return;
        }
        // The key is an entry of the table of the keymap.
        QVERIFY2(TableHas(key, command, when), qPrintable(key + " " + command));
        const auto asks = [&](const QString& heading) {
            QTRY_VERIFY_WITH_TIMEOUT(Asking(), TIMEOUT_MS);
            QTRY_VERIFY_WITH_TIMEOUT(HasTheKeyboard("sessionsQuestionCancel"),
                                     TIMEOUT_MS);
            QVERIFY2(TextOf("sessionsQuestionTitle").contains(heading),
                     qPrintable(TextOf("sessionsQuestionTitle")));
        };
        if (name == "Down") {
            Press(Qt::Key_Down);
            QTRY_COMPARE_WITH_TIMEOUT(CursorId(), BETA, TIMEOUT_MS);
        } else if (name == "Up") {
            MoveTo(BETA);
            Press(Qt::Key_Up);
            QTRY_COMPARE_WITH_TIMEOUT(CursorId(), ALPHA, TIMEOUT_MS);
        } else if (name == "Search") {
            // The search of the sessions is the palette of the window.
            Press(Qt::Key_F, SEARCH_MODIFIERS);
            QTRY_VERIFY_WITH_TIMEOUT(ThePaletteIsOpen(), TIMEOUT_MS);
            QTRY_VERIFY_WITH_TIMEOUT(ThePaletteField()->hasActiveFocus(),
                                     TIMEOUT_MS);
            QVERIFY(!ThePalette()->property("commandMode").toBool());
        } else if (name == "Left" || name == "Right") {
            MoveTo(BETA);
            const int all = Count();
            Press(Qt::Key_Left);
            QTRY_VERIFY_WITH_TIMEOUT(Count() < all, TIMEOUT_MS);
            if (name == "Right") {
                Press(Qt::Key_Right);
                QTRY_COMPARE_WITH_TIMEOUT(Count(), all, TIMEOUT_MS);
            }
        } else if (name == "Archive") {
            Press(ARCHIVE_KEY, ARCHIVE_MODIFIERS);
            asks("Archive");
        } else if (name == "Remove") {
            Press(REMOVE_KEY, REMOVE_MODIFIERS);
            asks("Delete \"" + ALPHA_TITLE + "\"");
        } else {
            Press(Qt::Key_R, RESPAWN_MODIFIERS);
            asks("Respawn \"" + ALPHA_TITLE + "\"");
        }
        // No key reached the agent without the answer of a dialog.
        Barrier();
        QCOMPARE(Commands(), QStringList{"stop " + GAMMA});
    }

    // The key of Report a Bug (Cmd+Shift+B, macOS only) is a key of the
    // window: with the keyboard in the list it opens the dialog, and the key
    // of the favorite of the form (Cmd+Shift+S) does not shadow it.
    void TheReportBugKeyOpensTheDialogWithTheKeyboardInTheList() {
#ifndef Q_OS_MACOS
        QSKIP(
            "shell.reportBug has no key on Linux: Ctrl+Shift+B is the "
            "program's");
#endif
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        GiveTheListTheKeyboard();
        const auto shown = [&] {
            const QObject* const dialog =
                Root()->findChild<QObject*>("bugReportDialog");
            return dialog != nullptr && dialog->property("visible").toBool();
        };
        QVERIFY(Root()->findChild<QObject*>("bugReportDialog") != nullptr);
        QVERIFY(!shown());
        Press(Qt::Key_B, Qt::ControlModifier | Qt::ShiftModifier);
        QTRY_VERIFY_WITH_TIMEOUT(shown(), TIMEOUT_MS);
    }

    // The single-letter keys of the list are gone: every letter and symbol the
    // list had does nothing. The table has no key of the list that is not an
    // arrow, Delete, or a key with Cmd or Ctrl.
    void ALetterTypedInTheListDoesNothing() {
        Start(true);
        if (QTest::currentTestFailed()) {
            return;
        }
        MoveTo(BETA);
        const int all = Count();
        const QStringList kinds = Kinds();
        for (const char letter : QByteArray("jkavmpzcexdr/,.")) {
            QTest::keyClick(Window(), letter);
        }
        for (const char letter : QByteArray("ZR?<>")) {
            QTest::keyClick(Window(), letter, Qt::ShiftModifier);
        }
        Barrier();
        WAIT_FOR_EFFECTS();
        QCOMPARE(CursorId(), BETA);
        QCOMPARE(Count(), all);
        QCOMPARE(Kinds(), kinds);
        QVERIFY(!Asking());
        QCOMPARE(PromptKind(), QString());
        QVERIFY(!HelpOpen());
        QVERIFY(ListView()->hasActiveFocus());
        QCOMPARE(TabNow(), QString("all"));
        QCOMPARE(ListWidth(), LIST_WIDTH);
        QCOMPARE(Commands(), QStringList{"stop " + GAMMA});
        QVERIFY(StoredDocument().value("pinned").toArray().isEmpty());
        QVERIFY(StoredDocument().value("folded").toArray().isEmpty());
        // The table: no key of the list is a letter or a symbol (the favorite
        // key of the form has a window modifier).
        const QStringList allowed = {"Down",       "Up",         "Left",
                                     "Right",      "Delete",     SEARCH_TEXT,
                                     ARCHIVE_TEXT, FAVORITE_TEXT};
        for (const QJsonValue& entry :
             Api_->Keymap().Table().value("bindings").toArray()) {
            const QJsonObject binding = entry.toObject();
            if (binding.value("when").toString() == "sessions.list") {
                QVERIFY2(allowed.contains(binding.value("key").toString()),
                         qPrintable(binding.value("key").toString() + " " +
                                    binding.value("command").toString()));
            }
        }
    }

    // The palette lists the commands with the keys the table gives them: the
    // default key with its panel for the list's own, the key of the window
    // alone for the remove and respawn commands, no key for the rest.
    void ThePaletteShowsTheKeysOfTheListCommands() {
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenPalette();
        if (QTest::currentTestFailed()) {
            return;
        }
        QCOMPARE(PaletteCell("sessions.next", "key").toString(),
                 QString("Down (sessions.list)"));
        QCOMPARE(PaletteCell("sessions.previous", "key").toString(),
                 QString("Up (sessions.list)"));
        QCOMPARE(PaletteCell("sessions.search", "key").toString(),
                 SEARCH_TEXT + " (sessions.list)");
        QCOMPARE(PaletteCell("sessions.foldCategory", "key").toString(),
                 QString("Left (sessions.list)"));
        QCOMPARE(PaletteCell("sessions.unfoldCategory", "key").toString(),
                 QString("Right (sessions.list)"));
        QCOMPARE(PaletteCell("sessions.archive", "key").toString(),
                 ARCHIVE_TEXT + " (sessions.list)");
        // The window's own keys, with no letter of the list beside them.
        QCOMPARE(PaletteCell("claude.remove", "key").toString(), REMOVE_TEXT);
        QCOMPARE(PaletteCell("claude.respawn", "key").toString(), RESPAWN_TEXT);
        for (const char* command :
             {"claude.respawnAll", "sessions.nextTab", "sessions.nextSort",
              "sessions.toggleArchive", "sessions.toggleCompact",
              "sessions.narrower", "sessions.wider", "sessions.pinCategory",
              "sessions.unfoldAll", "sessions.setCategory", "sessions.rename",
              "sessions.help"}) {
            QVERIFY2(PaletteCell(command, "key").toString().isEmpty(), command);
            // The row is there: the palette runs it.
            QVERIFY2(!PaletteCell(command, "commandId").toString().isEmpty(),
                     command);
        }
    }

    // keymap.json moves `sessions.next` from Down to G: G moves the cursor,
    // Down does nothing, and the help of the list names G.
    void KeymapJsonMovesAListKey() {
        FailOnWarnings();
        QVERIFY(WriteConfig(
            "keymap.json",
            R"([{"key": "Down", "command": null, "when": "sessions.list"},
                {"key": "G", "command": "sessions.next",
                 "when": "sessions.list", "repeat": true}])"));
        Boot(4, RECORDING_CLAUDE);
        if (QTest::currentTestFailed()) {
            return;
        }
        QCOMPARE(CursorId(), ALPHA);
        Press(Qt::Key_Down);
        WAIT_FOR_EFFECTS();
        QCOMPARE(CursorId(), ALPHA);
        Press(Qt::Key_G);
        QTRY_COMPARE_WITH_TIMEOUT(CursorId(), BETA, TIMEOUT_MS);

        RunFromThePalette("sessions.help");
        QTRY_VERIFY_WITH_TIMEOUT(HelpOpen(), TIMEOUT_MS);
        QString help;
        QTRY_VERIFY_WITH_TIMEOUT(
            [&] {
                help.clear();
                for (auto* text :
                     Part("sessionsHelp")->findChildren<QQuickItem*>()) {
                    help += text->property("text").toString() + "\n";
                }
                return help.contains("move the cursor");
            }(),
            TIMEOUT_MS);
        QVERIFY2(help.contains("G Up   move the cursor"), qPrintable(help));
    }

    // From the palette with the keyboard in the list: the command acts on the
    // row under the cursor, and the keyboard comes back where the command puts
    // it.
    void PaletteCommandsInTheListActOnTheCursorRow() {
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        GiveTheListTheKeyboard();
        RunFromThePalette("sessions.next");
        QTRY_COMPARE_WITH_TIMEOUT(CursorId(), BETA, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(ListView()->hasActiveFocus(), TIMEOUT_MS);

        RunFromThePalette("claude.remove");
        QTRY_VERIFY_WITH_TIMEOUT(Asking(), TIMEOUT_MS);
        QVERIFY2(TextOf("sessionsQuestionTitle").contains(BETA_TITLE),
                 qPrintable(TextOf("sessionsQuestionTitle")));
        QTRY_VERIFY_WITH_TIMEOUT(HasTheKeyboard("sessionsQuestionCancel"),
                                 TIMEOUT_MS);
        Press(Qt::Key_Escape);
        QTRY_VERIFY_WITH_TIMEOUT(!Asking(), TIMEOUT_MS);

        // The keyboard goes where the command sends it: the palette on the
        // sessions, the field of the name.
        RunFromThePalette("sessions.search");
        QTRY_VERIFY_WITH_TIMEOUT(ThePaletteIsOpen(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(ThePaletteField()->hasActiveFocus(),
                                 TIMEOUT_MS);
        QVERIFY(!ThePalette()->property("commandMode").toBool());
        Press(Qt::Key_Escape);
        QTRY_VERIFY_WITH_TIMEOUT(!ThePaletteIsOpen(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(ListView()->hasActiveFocus(), TIMEOUT_MS);
        RunFromThePalette("sessions.rename");
        QTRY_COMPARE_WITH_TIMEOUT(PromptKind(), QString("rename"), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(HasTheKeyboard("sessionRenameInput"),
                                 TIMEOUT_MS);
        Press(Qt::Key_Escape);
        QTRY_COMPARE_WITH_TIMEOUT(PromptKind(), QString(), TIMEOUT_MS);
        Barrier();
        QCOMPARE(Commands(), QStringList{"stop " + GAMMA});
    }

    // With the keyboard in the terminal the palette's command is the linked
    // list's: the cursor moves, and a command over a session takes the session
    // of the terminal, not the row under the cursor.
    void PaletteCommandsInATerminalActOnTheLinkedList() {
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        ShowAlphaWithTheCursorOnBeta();
        if (QTest::currentTestFailed()) {
            return;
        }
        RunFromThePalette("sessions.next");
        QTRY_COMPARE_WITH_TIMEOUT(CursorId(), GAMMA, TIMEOUT_MS);
        GiveTheTerminalTheKeyboard();

        RunFromThePalette("claude.remove");
        QTRY_VERIFY_WITH_TIMEOUT(Asking(), TIMEOUT_MS);
        QVERIFY2(TextOf("sessionsQuestionTitle").contains(ALPHA_TITLE),
                 qPrintable(TextOf("sessionsQuestionTitle")));
        Press(Qt::Key_Escape);
        QTRY_VERIFY_WITH_TIMEOUT(!Asking(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Terminal()->hasActiveFocus(), TIMEOUT_MS);

        RunFromThePalette("sessions.rename");
        QTRY_COMPARE_WITH_TIMEOUT(PromptKind(), QString("rename"), TIMEOUT_MS);
        QCOMPARE(TextOf("sessionRenameInput"), ALPHA_TITLE);
        Press(Qt::Key_Escape);
        QTRY_COMPARE_WITH_TIMEOUT(PromptKind(), QString(), TIMEOUT_MS);
    }

    // The list of the session in the terminal is hidden: its category folded
    // (the list has no search to hide a row). The commands of the palette take
    // the category and the name from the data of the list, not from a row: set
    // category and rename open their fields with the real values, fold and pin
    // act on the real category.
    void PaletteCommandsInATerminalReadTheSessionWhoseRowIsHidden_data() {
        QTest::addColumn<QString>("hidden");
        QTest::addColumn<QString>("command");
        for (const QString hidden : {"fold"}) {
            for (const QString command :
                 {"setCategory", "rename", "pinCategory", "foldCategory"}) {
                QTest::newRow(qPrintable(hidden + "-" + command))
                    << hidden << command;
            }
        }
    }

    void PaletteCommandsInATerminalReadTheSessionWhoseRowIsHidden() {
        QFETCH(QString, hidden);
        QFETCH(QString, command);
        const QString given = QStringLiteral("Release notes");
        Start(true, QJsonObject{{"names", QJsonObject{{KeyOf(BETA), given}}}});
        if (QTest::currentTestFailed()) {
            return;
        }
        int row = -1;
        for (int session = 0; session < Count(); ++session) {
            if (IdAt(session) == BETA) {
                row = session;
            }
        }
        QVERIFY(row >= 0);
        OpenRow(row);
        if (QTest::currentTestFailed()) {
            return;
        }
        BackToList();
        if (QTest::currentTestFailed()) {
            return;
        }
        const int all = Count();
        if (hidden == "fold") {
            Press(Qt::Key_Left);
            QTRY_VERIFY_WITH_TIMEOUT(Count() < all, TIMEOUT_MS);
        }
        GiveTheTerminalTheKeyboard();
        RunFromThePalette("sessions." + command);
        if (QTest::currentTestFailed()) {
            return;
        }
        if (command == "setCategory") {
            // The field has the category of the session, and Enter keeps it.
            QTRY_COMPARE_WITH_TIMEOUT(PromptKind(), QString("category"),
                                      TIMEOUT_MS);
            QTRY_COMPARE_WITH_TIMEOUT(TextOf("sessionsPromptInput"),
                                      QString("Ops"), TIMEOUT_MS);
            Press(Qt::Key_Return);
            QTRY_COMPARE_WITH_TIMEOUT(PromptKind(), QString(), TIMEOUT_MS);
            WAIT_FOR_EFFECTS();
            QCOMPARE(StoredDocument()
                         .value("categories")
                         .toObject()
                         .value(KeyOf(BETA))
                         .toString(),
                     QString("Ops"));
        } else if (command == "rename") {
            // The field has the name the user gave, not the agent's title.
            QTRY_COMPARE_WITH_TIMEOUT(PromptKind(), QString("rename"),
                                      TIMEOUT_MS);
            QTRY_COMPARE_WITH_TIMEOUT(TextOf("sessionRenameInput"), given,
                                      TIMEOUT_MS);
            Press(Qt::Key_Escape);
            QTRY_COMPARE_WITH_TIMEOUT(PromptKind(), QString(), TIMEOUT_MS);
        } else if (command == "pinCategory") {
            QTRY_COMPARE_WITH_TIMEOUT(
                StoredDocument().value("pinned").toArray(), QJsonArray{"Ops"},
                TIMEOUT_MS);
        } else {
            // The category is folded: it was by Left already, and the search
            // did not fold it.
            QTRY_COMPARE_WITH_TIMEOUT(
                StoredDocument().value("folded").toArray(), QJsonArray{"Ops"},
                TIMEOUT_MS);
        }
        Barrier();
        QCOMPARE(Commands(), QStringList{"stop " + GAMMA});
    }

    // The question of archive is about the session, not the view of the list:
    // from a terminal with the list in the Archive view, the session that is
    // not archived is asked about, and one that is archived is restored with
    // the list in the Sessions view.
    void ArchiveFromATerminalDecidesBySessionNotByView() {
        Start(false, QJsonObject{{"archived", QJsonArray{KeyOf(BETA)}}}, 3);
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenRow(0);
        QCOMPARE(SelectedId(), ALPHA);
        BackToList();
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(List()->setProperty("viewArchive", true));
        QTRY_COMPARE_WITH_TIMEOUT(Count(), 1, TIMEOUT_MS);
        GiveTheTerminalTheKeyboard();
        RunFromThePalette("sessions.archive");
        QTRY_VERIFY_WITH_TIMEOUT(Asking(), TIMEOUT_MS);
        QVERIFY2(TextOf("sessionsQuestionTitle").contains(ALPHA_TITLE),
                 qPrintable(TextOf("sessionsQuestionTitle")));
        Press(Qt::Key_Escape);
        QTRY_VERIFY_WITH_TIMEOUT(!Asking(), TIMEOUT_MS);
        Barrier();
        QCOMPARE(Commands(), QStringList{"stop " + GAMMA});
    }

    void ArchiveFromATerminalRestoresItsArchivedSession() {
        Start(false, QJsonObject{{"archived", QJsonArray{KeyOf(BETA)}}}, 3);
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(List()->setProperty("viewArchive", true));
        QTRY_COMPARE_WITH_TIMEOUT(Count(), 1, TIMEOUT_MS);
        OpenRow(0);
        QCOMPARE(SelectedId(), BETA);
        BackToList();
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(List()->setProperty("viewArchive", false));
        QTRY_COMPARE_WITH_TIMEOUT(Count(), 3, TIMEOUT_MS);
        GiveTheTerminalTheKeyboard();
        RunFromThePalette("sessions.archive");
        QTRY_COMPARE_WITH_TIMEOUT(Count(), 4, TIMEOUT_MS);
        QVERIFY(!Asking());
        QTRY_VERIFY_WITH_TIMEOUT(
            StoredDocument().value("archived").toArray().isEmpty(), TIMEOUT_MS);
        Barrier();
        QCOMPARE(Commands(), QStringList{"stop " + GAMMA});
    }

    // The commands of the agent in the palette act on the list only when the
    // keyboard is in it. With the keyboard in no panel (a dialog or the bottom
    // area has it) the command goes to the owner that had it last, the list;
    // the list does not ask about the row under its cursor then.
    void AgentCommandsOfThePaletteAskNothingWhenTheListHasNoKeyboard() {
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        // The list is the panel that had the keyboard last: it gets it again.
        GiveTheTerminalTheKeyboard();
        GiveTheListTheKeyboard();
        // An item of no panel takes the keyboard, as a dialog does.
        QQuickItem outside;
        outside.setParentItem(Window()->contentItem());
        outside.forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(outside.hasActiveFocus(), TIMEOUT_MS);
        QVERIFY(!ListView()->hasActiveFocus() && !Terminal()->hasActiveFocus());
        for (const QString& command : {"claude.remove", "claude.respawn"}) {
            RunFromThePalette(command);
            WAIT_FOR_EFFECTS();
            QVERIFY2(!Asking(), qPrintable(command));
        }
        Barrier();
        QVERIFY(!Asking());
        QCOMPARE(Commands(), QStringList{"stop " + GAMMA});
    }

    // The commands over a row or a category (archive, rename, set category,
    // fold, pin) do nothing when the keyboard is in no list and in no terminal
    // a list feeds (a dialog or the bottom area has it), as the agent's
    // commands do; the view commands act on the first list.
    void RowCommandsOfThePaletteDoNothingWhenTheKeyboardIsOutsideTheLists() {
        Start(true);
        if (QTest::currentTestFailed()) {
            return;
        }
        const int all = Count();
        const QString cursor = CursorId();
        GiveTheTerminalTheKeyboard();
        GiveTheListTheKeyboard();
        // An item of no panel takes the keyboard, as a dialog does.
        QQuickItem outside;
        outside.setParentItem(Window()->contentItem());
        outside.forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(outside.hasActiveFocus(), TIMEOUT_MS);
        for (const QString& command :
             {"sessions.archive", "sessions.rename", "sessions.setCategory",
              "sessions.foldCategory", "sessions.unfoldCategory",
              "sessions.pinCategory"}) {
            RunFromThePalette(command);
            WAIT_FOR_EFFECTS();
            QVERIFY2(!Asking(), qPrintable(command));
            QVERIFY2(PromptKind().isEmpty(), qPrintable(command));
            QVERIFY2(!StripHas("failed"), qPrintable(command));
        }
        Barrier();
        QCOMPARE(Count(), all);
        QCOMPARE(CursorId(), cursor);
        QVERIFY(StoredDocument().value("folded").toArray().isEmpty());
        QVERIFY(StoredDocument().value("pinned").toArray().isEmpty());
        QCOMPARE(Commands(), QStringList{"stop " + GAMMA});

        // A view command still acts on the first list.
        RunFromThePalette("sessions.next");
        QTRY_VERIFY_WITH_TIMEOUT(CursorId() != cursor, TIMEOUT_MS);
    }

    // The help from the palette takes the keyboard into the list, so that Esc
    // closes it; Esc gives the keyboard back to where it was (the terminal, or
    // the list when it started there).
    void TheHelpTakesTheKeyboardAndEscGivesItBack() {
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        ShowAlphaWithTheCursorOnBeta();
        if (QTest::currentTestFailed()) {
            return;
        }
        RunFromThePalette("sessions.help");
        QTRY_VERIFY_WITH_TIMEOUT(HelpOpen(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(ListView()->hasActiveFocus(), TIMEOUT_MS);
        Press(Qt::Key_Escape);
        QTRY_VERIFY_WITH_TIMEOUT(!HelpOpen(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Terminal()->hasActiveFocus(), TIMEOUT_MS);

        // From the list: the list has the keyboard after Esc too.
        GiveTheListTheKeyboard();
        RunFromThePalette("sessions.help");
        QTRY_VERIFY_WITH_TIMEOUT(HelpOpen(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(ListView()->hasActiveFocus(), TIMEOUT_MS);
        Press(Qt::Key_Escape);
        QTRY_VERIFY_WITH_TIMEOUT(!HelpOpen(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(ListView()->hasActiveFocus(), TIMEOUT_MS);
    }

    // A window with no list: the palette's command says why nothing happened,
    // in the strip, and sends nothing to the agent.
    void WithoutAListACommandSaysWhyInTheStrip() {
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        Shell_->SetLayout(Layout{.Root = TerminalOnly()});
        QTRY_VERIFY_WITH_TIMEOUT(PanelByInstance("terminal") != nullptr &&
                                     PanelByInstance("list") == nullptr,
                                 TIMEOUT_MS);
        Terminal()->forceActiveFocus();
        RunFromThePalette("sessions.next");
        QTRY_VERIFY_WITH_TIMEOUT(
            StripHas("Move the cursor to the next session failed: the handler "
                     "of sessions.next threw: Error: no list of sessions is "
                     "shown"),
            TIMEOUT_MS);
        RunFromThePalette("sessions.rename");
        QTRY_VERIFY_WITH_TIMEOUT(
            StripHas("Rename the session failed: the handler of "
                     "sessions.rename threw: Error: no list of sessions is "
                     "shown"),
            TIMEOUT_MS);
    }

    // The letters typed into the search field, the name field and the category
    // field are text: they run no command. So are Left, Right and Delete,
    // which are keys of commands in the list (fold, unfold, archive): in a
    // field they move the caret and delete a character.
    void KeysWithoutAModifierInTheFieldsEditTheText() {
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        MoveTo(BETA);
        const QString typed = QStringLiteral("jkdrxaz");
        const auto type = [&] {
            for (const QChar letter : typed) {
                QTest::keyClick(Window(), letter.toLatin1());
            }
            QTest::keyClick(Window(), 'R', Qt::ShiftModifier);
        };
        // "ab", the caret one to the left, X typed, and the character after
        // the caret deleted: "aXb" becomes "aX".
        const auto edit = [&](const QString& field) {
            QTest::keyClick(Window(), 'a');
            QTest::keyClick(Window(), 'b');
            Press(Qt::Key_Left);
            QTest::keyClick(Window(), 'X');
            Press(Qt::Key_Left);
            Press(Qt::Key_Right);
            QTRY_COMPARE_WITH_TIMEOUT(TextOf(field), QString("aXb"),
                                      TIMEOUT_MS);
            Press(Qt::Key_Delete);
            QTRY_COMPARE_WITH_TIMEOUT(TextOf(field), QString("aX"), TIMEOUT_MS);
        };
        const auto nothingRan = [&] {
            QVERIFY(!Asking());
            QCOMPARE(Count(), 4);
            QVERIFY(StoredDocument().value("folded").toArray().isEmpty());
            QCOMPARE(CursorId(), BETA);
        };

        for (const auto& [name, kind] :
             {std::pair{QString("sessions.rename"), QString("rename")},
              std::pair{QString("sessions.setCategory"),
                        QString("category")}}) {
            RunFromThePalette(name);
            const QString input = kind == "rename"
                                      ? QString("sessionRenameInput")
                                      : QString("sessionsPromptInput");
            QTRY_COMPARE_WITH_TIMEOUT(PromptKind(), kind, TIMEOUT_MS);
            QTRY_VERIFY_WITH_TIMEOUT(HasTheKeyboard(input), TIMEOUT_MS);
            while (!TextOf(input).isEmpty()) {
                Press(Qt::Key_Backspace);
            }
            type();
            QTRY_COMPARE_WITH_TIMEOUT(TextOf(input), typed + "R", TIMEOUT_MS);
            while (!TextOf(input).isEmpty()) {
                Press(Qt::Key_Backspace);
            }
            edit(input);
            nothingRan();
            QCOMPARE(PromptKind(), kind);
            Press(Qt::Key_Escape);
            QTRY_COMPARE_WITH_TIMEOUT(PromptKind(), QString(), TIMEOUT_MS);
        }

        QCOMPARE(TabNow(), QString("all"));
        QCOMPARE(Slot(LIST)
                     ->findChild<QQuickItem*>("panelHeaderTitle")
                     ->property("text")
                     .toString(),
                 QString("Sessions"));
        Barrier();
        QCOMPARE(Commands(), QStringList{"stop " + GAMMA});
    }

    // Cmd+Backspace (macOS) and Alt+Backspace edit the text of the
    // name and category prompts: the first erases to the start
    // of the line, the second a word, and the archive key asks about nothing
    // (the window does not take the chord from the field). On other platforms
    // the archive key is Delete, a key without a modifier, which deletes the
    // character after the caret.
    void TheEraseChordsOfTheFieldsEditTheTextAndAskNothing() {
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        MoveTo(BETA);
        const auto typeWord = [&](const QString& field, const char* word) {
            const QString before = TextOf(field);
            for (const char* letter = word; *letter != '\0'; ++letter) {
                QTest::keyClick(Window(), *letter);
            }
            QTRY_COMPARE_WITH_TIMEOUT(TextOf(field), before + word, TIMEOUT_MS);
        };
        const auto eraseAndAskNothing = [&](const QString& field) {
            // The name of a row is selected when the field opens: End puts the
            // caret after it, and the word is added, not typed over it.
            Press(Qt::Key_End);
            typeWord(field, " xy");
            const QString withWord = TextOf(field);
#ifdef Q_OS_MACOS
            // The word before the caret goes.
            Press(Qt::Key_Backspace, Qt::AltModifier);
            QTRY_VERIFY_WITH_TIMEOUT(!TextOf(field).contains("xy"), TIMEOUT_MS);
            QVERIFY(TextOf(field).size() < withWord.size());
            typeWord(field, "ab");
#endif
            // The archive key, with the rows shown or not: no question; on
            // macOS the field erases text (as far back as Qt takes the chord).
            [[maybe_unused]] const QString beforeArchiveKey = TextOf(field);
            Press(ARCHIVE_KEY, ARCHIVE_MODIFIERS);
            WAIT_FOR_EFFECTS();
#ifdef Q_OS_MACOS
            QTRY_VERIFY_WITH_TIMEOUT(
                TextOf(field).size() < beforeArchiveKey.size(), TIMEOUT_MS);
#else
            QCOMPARE(TextOf(field), withWord);
#endif
            QVERIFY(!Asking());
            QVERIFY(StoredDocument().value("folded").toArray().isEmpty());
        };

        RunFromThePalette("sessions.rename");
        QTRY_COMPARE_WITH_TIMEOUT(PromptKind(), QString("rename"), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(HasTheKeyboard("sessionRenameInput"),
                                 TIMEOUT_MS);
        eraseAndAskNothing("sessionRenameInput");
        Press(Qt::Key_Escape);
        QTRY_COMPARE_WITH_TIMEOUT(PromptKind(), QString(), TIMEOUT_MS);

        RunFromThePalette("sessions.setCategory");
        QTRY_COMPARE_WITH_TIMEOUT(PromptKind(), QString("category"),
                                  TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(HasTheKeyboard("sessionsPromptInput"),
                                 TIMEOUT_MS);
        eraseAndAskNothing("sessionsPromptInput");
        Press(Qt::Key_Escape);
        QTRY_COMPARE_WITH_TIMEOUT(PromptKind(), QString(), TIMEOUT_MS);

        Barrier();
        QCOMPARE(Commands(), QStringList{"stop " + GAMMA});
    }

    // Cmd+Backspace is the archive key of the list and, in a terminal, the key
    // that erases to the start of the line (`terminal.deleteToLineStart`, with
    // `when` `terminal.view`): in the list it reaches the archive and not the
    // terminal command, in the terminal the terminal command and not the
    // archive. Elsewhere the archive key is Delete, which a terminal gets as
    // it is.
    void TheArchiveKeyOfTheListAndTheTerminalsEraseKeyDoNotMeet() {
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        QStringList started;
        connect(&Api_->Commands(), &api::CommandService::Started, this,
                [&](const QString& command) { started.append(command); });
        QVERIFY(ListView()->hasActiveFocus());
        Press(ARCHIVE_KEY, ARCHIVE_MODIFIERS);
        QTRY_VERIFY_WITH_TIMEOUT(Asking(), TIMEOUT_MS);
        QCOMPARE(started, QStringList{"sessions.archive"});
        Press(Qt::Key_Escape);
        QTRY_VERIFY_WITH_TIMEOUT(!Asking(), TIMEOUT_MS);

        started.clear();
        OpenRow(0);
        if (QTest::currentTestFailed()) {
            return;
        }
        GiveTheTerminalTheKeyboard();
        Press(ARCHIVE_KEY, ARCHIVE_MODIFIERS);
        WAIT_FOR_EFFECTS();
        QVERIFY(!Asking());
#ifdef Q_OS_MACOS
        QCOMPARE(started, QStringList{"terminal.deleteToLineStart"});
#else
        QVERIFY2(started.isEmpty(), qPrintable(started.join(',')));
#endif
        Barrier();
        QCOMPARE(Commands(), QStringList{"stop " + GAMMA});
    }

    // The remove and respawn keys of the window and the respawn-all command of
    // the palette open the dialog with the keyboard on Cancel: Enter answers
    // no.
    void TheCommandsOfTheAgentAskWithTheKeyboardOnCancel() {
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        for (const QString heading : {"Delete", "Respawn", "Respawn all"}) {
            if (heading == "Delete") {
                Press(REMOVE_KEY, REMOVE_MODIFIERS);
            } else if (heading == "Respawn") {
                Press(Qt::Key_R, RESPAWN_MODIFIERS);
            } else {
                RunFromThePalette("claude.respawnAll");
            }
            QTRY_VERIFY_WITH_TIMEOUT(Asking(), TIMEOUT_MS);
            QTRY_VERIFY_WITH_TIMEOUT(HasTheKeyboard("sessionsQuestionCancel"),
                                     TIMEOUT_MS);
            QVERIFY2(TextOf("sessionsQuestionTitle").startsWith(heading),
                     qPrintable(TextOf("sessionsQuestionTitle")));
            Press(Qt::Key_Return);
            QTRY_VERIFY_WITH_TIMEOUT(!Asking(), TIMEOUT_MS);
            QTRY_VERIFY_WITH_TIMEOUT(ListView()->hasActiveFocus(), TIMEOUT_MS);
        }
        Barrier();
        QCOMPARE(Commands(), QStringList{"stop " + GAMMA});
    }

    // n is no key of the list: no prompt opens and nothing is sent. A new
    // session is the key of the window (Cmd+N, Ctrl+Shift+N), which opens the
    // form with the keyboard on its task.
    void NInTheListDoesNothingAndTheKeyOfTheWindowOpensTheForm() {
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(ListView()->hasActiveFocus());
        const int row = Cursor();
        Press(Qt::Key_N);
        Press(Qt::Key_N, Qt::ShiftModifier);
        Barrier();
        WAIT_FOR_EFFECTS();
        QCOMPARE(PromptKind(), QString());
        QVERIFY(!PanelOf(LIST)->property("newOpen").toBool());
        QVERIFY(!Asking());
        QVERIFY(ListView()->hasActiveFocus());
        QCOMPARE(Cursor(), row);
        QCOMPARE(Commands(), QStringList{"stop " + GAMMA});

        Press(Qt::Key_N, NEW_MODIFIERS);
        QTRY_VERIFY_WITH_TIMEOUT(PanelOf(LIST)->property("newOpen").toBool(),
                                 TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(HasTheKeyboard("sessionsNewTask"), TIMEOUT_MS);
    }

    // The respawn key of the window with the keyboard in the list does what r
    // does: it asks about the row under the cursor, with the keyboard on
    // Cancel. Enter and Esc answer no and send nothing; Tab and Space send
    // exactly `respawn <the row>`.
    void TheRespawnKeyOfTheWindowInTheListAsksAboutTheRowUnderTheCursor() {
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        MoveTo(BETA);
        for (const Qt::Key no : {Qt::Key_Return, Qt::Key_Escape}) {
            Press(Qt::Key_R, RESPAWN_MODIFIERS);
            QTRY_VERIFY_WITH_TIMEOUT(Asking(), TIMEOUT_MS);
            QTRY_VERIFY_WITH_TIMEOUT(HasTheKeyboard("sessionsQuestionCancel"),
                                     TIMEOUT_MS);
            QVERIFY2(TextOf("sessionsQuestionTitle")
                         .startsWith("Respawn \"" + BETA_TITLE + "\""),
                     qPrintable(TextOf("sessionsQuestionTitle")));
            Press(no);
            QTRY_VERIFY_WITH_TIMEOUT(!Asking(), TIMEOUT_MS);
        }
        Press(Qt::Key_R, RESPAWN_MODIFIERS);
        AnswerYes();
        // What the two answers no sent would be here before the respawn. The
        // barrier waits for the command: the daemon runs the requests of the
        // agent side by side, so it is not ordered with them.
        QTRY_COMPARE_WITH_TIMEOUT(Commands(), QStringList{"respawn " + BETA},
                                  TIMEOUT_MS);
        Barrier();
        QVERIFY(!Asking());
        QCOMPARE(Commands(), (QStringList{"respawn " + BETA, "stop " + GAMMA}));
    }

    // The answer of `plugins.list` comes before the window hears that it is
    // connected: pluginsChanged finds the list not connected and no other
    // comes, so the list has no handler of the agent's commands and the key
    // reaches only the window's last-resort one, which asks nothing.
    void TheListHasTheAgentCommandsWhenThePluginsAnswerBeforeConnected() {
        ConnectedAfterPlugins_ = true;
        ConnectedAfterPanels_ = true;
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        MoveTo(BETA);
        Press(Qt::Key_R, RESPAWN_MODIFIERS);
        QTRY_VERIFY_WITH_TIMEOUT(Asking(), TIMEOUT_MS);
        Press(Qt::Key_Escape);
        QTRY_VERIFY_WITH_TIMEOUT(!Asking(), TIMEOUT_MS);
    }

    // The same for the remove key of the window: it asks about the row under
    // the cursor, as d does.
    void TheRemoveKeyOfTheWindowInTheListAsksAboutTheRowUnderTheCursor() {
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        MoveTo(BETA);
        Press(REMOVE_KEY, REMOVE_MODIFIERS);
        QTRY_VERIFY_WITH_TIMEOUT(Asking(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(HasTheKeyboard("sessionsQuestionCancel"),
                                 TIMEOUT_MS);
        QVERIFY2(TextOf("sessionsQuestionTitle")
                     .startsWith("Delete \"" + BETA_TITLE + "\""),
                 qPrintable(TextOf("sessionsQuestionTitle")));
        Press(Qt::Key_Return);
        QTRY_VERIFY_WITH_TIMEOUT(!Asking(), TIMEOUT_MS);
        Press(REMOVE_KEY, REMOVE_MODIFIERS);
        AnswerYes();
        QTRY_COMPARE_WITH_TIMEOUT(Commands(), QStringList{"rm " + BETA},
                                  TIMEOUT_MS);
        Barrier();
        QVERIFY(!Asking());
        QCOMPARE(Commands(), (QStringList{"rm " + BETA, "stop " + GAMMA}));
    }

    // The answer yes of the dialog runs the command with its own args, which
    // the list's handler leaves to roostd: the dialog does not open again, and
    // the agent gets one command (`respawnAll` once held no args and came back
    // to the list's handler).
    void TheAnswerYesRunsTheCommandOnceAndTheDialogDoesNotReopen_data() {
        QTest::addColumn<QString>("command");
        QTest::addColumn<QString>("sent");
        QTest::newRow("remove") << "claude.remove" << ("rm " + ALPHA);
        QTest::newRow("respawn") << "claude.respawn" << ("respawn " + ALPHA);
        QTest::newRow("respawnAll")
            << "claude.respawnAll" << QString("respawn --all");
    }

    void TheAnswerYesRunsTheCommandOnceAndTheDialogDoesNotReopen() {
        QFETCH(QString, command);
        QFETCH(QString, sent);
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        if (command == "claude.remove") {
            Press(REMOVE_KEY, REMOVE_MODIFIERS);
        } else if (command == "claude.respawn") {
            Press(Qt::Key_R, RESPAWN_MODIFIERS);
        } else {
            RunFromThePalette(command);
        }
        AnswerYes();
        QTRY_COMPARE_WITH_TIMEOUT(Commands(), QStringList{sent}, TIMEOUT_MS);
        Barrier();
        WAIT_FOR_EFFECTS();
        QVERIFY(!Asking());
        QCOMPARE(Commands(), (QStringList{sent, "stop " + GAMMA}));
    }

    // The buttons of a row are on the row under the mouse and nowhere else:
    // not on the open row and not on the cursor row.
    void TheRowButtonsAreOnTheRowUnderTheMouseOnly() {
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        // Row 0 is the open one, the cursor is on row 1.
        OpenRow(0);
        // The open session took the keyboard to the terminal.
        ListView()->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(ListView()->hasActiveFocus(), TIMEOUT_MS);
        Press(Qt::Key_Down);
        QTRY_COMPARE_WITH_TIMEOUT(CursorId(), BETA, TIMEOUT_MS);
        QCOMPARE(SelectedId(), ALPHA);
        LeaveTheList();
        QTRY_VERIFY_WITH_TIMEOUT(!ButtonsShown(0), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!ButtonsShown(1), TIMEOUT_MS);
        QVERIFY(!ButtonsShown(2));

        // The hover is the barrier: the rows were given their say by now.
        HoverRow(2);
        QVERIFY(!ButtonsShown(0));
        QVERIFY(!ButtonsShown(1));
        // The buttons lie over the title line: they do not move the title.
        QQuickItem* const title = InRow(2, "sessionTitle");
        QVERIFY(title != nullptr && InRow(2, "sessionRename") != nullptr);
        const qreal titleWidth = title->width();
        LeaveTheList();
        QTRY_VERIFY_WITH_TIMEOUT(!ButtonsShown(2), TIMEOUT_MS);
        QCOMPARE(title->width(), titleWidth);
    }

    // The buttons and their cover stay on the title line: the second line of
    // the row (its right end, where a long path ends) is never hidden by them.
    void TheRowButtonsDoNotReachTheSecondLine() {
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        HoverRow(1);
        const auto sceneRect = [&](const char* name) {
            QQuickItem* const item = InRow(1, name);
            return item == nullptr
                       ? QRectF()
                       : QRectF(item->mapToScene(QPointF(0, 0)), item->size());
        };
        const QRectF detail = sceneRect("sessionDetail");
        QVERIFY(!detail.isEmpty());
        for (const char* name : {"sessionActionsCover", "sessionActions",
                                 "sessionRename", "sessionDelete"}) {
            const QRectF part = sceneRect(name);
            QVERIFY2(!part.isEmpty(), name);
            QVERIFY2(!part.intersects(detail),
                     qPrintable(QString("%1 %2,%3 %4x%5 reaches the detail "
                                        "%6,%7 %8x%9")
                                    .arg(name)
                                    .arg(part.x())
                                    .arg(part.y())
                                    .arg(part.width())
                                    .arg(part.height())
                                    .arg(detail.x())
                                    .arg(detail.y())
                                    .arg(detail.width())
                                    .arg(detail.height())));
        }
    }

    // The rename button opens the field in its own row, not in the row under
    // the cursor, and the name lands.
    void TheRenameButtonOpensTheFieldOfItsRow() {
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        HoverRow(1);
        ClickItem(InRow(1, "sessionRename"));
        QTRY_COMPARE_WITH_TIMEOUT(PromptKind(), QString("rename"), TIMEOUT_MS);
        QQuickItem* const field = InRow(1, "sessionRenameInput");
        QVERIFY(field != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(field->hasActiveFocus(), TIMEOUT_MS);
        QVERIFY(field->isVisible());
        QVERIFY(InRow(0, "sessionRenameInput") == nullptr ||
                !InRow(0, "sessionRenameInput")->isVisible());
        // Not the field of the footer; the row has its height and no buttons.
        QVERIFY(!Part("sessionsPrompt")->isVisible());
        QVERIFY(!ButtonsShown(1));
        QCOMPARE(field->property("text").toString(), BETA_TITLE);
        QCOMPARE(field->property("selectedText").toString(), BETA_TITLE);
        // The cursor goes to the row that has the field.
        QTRY_COMPARE_WITH_TIMEOUT(CursorId(), BETA, TIMEOUT_MS);
        // The frame of the field is in the row, with room right of it.
        QQuickItem* const frame = InRow(1, "sessionRenameFrame");
        QVERIFY(frame != nullptr && frame->isVisible());
        QQuickItem* const row = RowItem(1);
        QVERIFY(frame->mapToItem(row, QPointF(frame->width(), 0)).x() <=
                row->width() - 8);
        QVERIFY(frame->mapToItem(row, QPointF(0, 0)).y() >= 0);
        QVERIFY(frame->mapToItem(row, QPointF(0, frame->height())).y() <=
                row->height());
        Type("renamed");
        QTRY_COMPARE_WITH_TIMEOUT(field->property("text").toString(),
                                  QString("renamed"), TIMEOUT_MS);
        Press(Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(PromptKind(), QString(), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Role(ViewRow(1), "title").toString(),
                                  QString("renamed"), TIMEOUT_MS);
        QCOMPARE(Role(ViewRow(0), "title").toString(), ALPHA_TITLE);
        QTRY_VERIFY_WITH_TIMEOUT(ListView()->hasActiveFocus(), TIMEOUT_MS);
    }

    // A button of another row ends the open edit and does its own work: the
    // question of the row appears, with no error left over.
    void TheDeleteButtonOfAnotherRowEndsTheOpenEdit() {
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        HoverRow(1);
        ClickItem(InRow(1, "sessionRename"));
        QTRY_COMPARE_WITH_TIMEOUT(PromptKind(), QString("rename"), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(
            InRow(1, "sessionRenameInput")->hasActiveFocus(), TIMEOUT_MS);
        HoverRow(0);
        ClickItem(InRow(0, "sessionDelete"));
        QTRY_VERIFY_WITH_TIMEOUT(Asking(), TIMEOUT_MS);
        QVERIFY2(TextOf("sessionsQuestionTitle")
                     .startsWith("Delete \"" + ALPHA_TITLE + "\""),
                 qPrintable(TextOf("sessionsQuestionTitle")));
        QCOMPARE(PromptKind(), QString());
        QVERIFY2(!Part("sessionsError")->isVisible(),
                 qPrintable(TextOf("sessionsError")));
        ClickItem(Part("sessionsQuestionCancel"));
        QTRY_VERIFY_WITH_TIMEOUT(!Asking(), TIMEOUT_MS);
        Barrier();
        QCOMPARE(Commands(), QStringList{"stop " + GAMMA});
    }

    // The session is hidden by the tab: the rename shows the All tab, as the
    // reveal of an archived or folded one does, and opens the field.
    void RenameOfASessionHiddenByTheTabShowsItAndOpensTheField() {
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        const QVariantMap ref{{"agent", Role(ViewRow(0), "agent")},
                              {"id", ALPHA}};
        List()->setProperty("tab", "unread");
        QTRY_VERIFY_WITH_TIMEOUT(
            [&] {
                int row = 0;
                QMetaObject::invokeMethod(List(), "rowOf",
                                          Q_RETURN_ARG(int, row),
                                          Q_ARG(QVariant, ref));
                return row < 0;
            }(),
            TIMEOUT_MS);
        QVERIFY(QMetaObject::invokeMethod(PanelOf(LIST), "openRename",
                                          Q_ARG(QVariant, ref)));
        QCOMPARE(TabNow(), QString("all"));
        QCOMPARE(PromptKind(), QString("rename"));
        QTRY_VERIFY_WITH_TIMEOUT(
            InRow(0, "sessionRenameInput") != nullptr &&
                InRow(0, "sessionRenameInput")->hasActiveFocus(),
            TIMEOUT_MS);
    }

    // Esc and the loss of the focus put the title back; the keys of the list
    // do not run while the name is typed.
    void TheFieldOfARowCancelsAndTakesTheKeys() {
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        RunFromThePalette("sessions.rename");
        QTRY_COMPARE_WITH_TIMEOUT(PromptKind(), QString("rename"), TIMEOUT_MS);
        QQuickItem* const field = InRow(0, "sessionRenameInput");
        QVERIFY(field != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(field->hasActiveFocus(), TIMEOUT_MS);
        QCOMPARE(field->property("text").toString(), ALPHA_TITLE);
        // j and k are letters of the name, not moves of the cursor.
        Type("jk");
        QTRY_COMPARE_WITH_TIMEOUT(field->property("text").toString(),
                                  QString("jk"), TIMEOUT_MS);
        QCOMPARE(CursorId(), ALPHA);
        Press(Qt::Key_Escape);
        QTRY_COMPARE_WITH_TIMEOUT(PromptKind(), QString(), TIMEOUT_MS);
        QCOMPARE(Role(ViewRow(0), "title").toString(), ALPHA_TITLE);

        // A click on another row takes the keyboard: the edit is dropped.
        RunFromThePalette("sessions.rename");
        QTRY_COMPARE_WITH_TIMEOUT(PromptKind(), QString("rename"), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(
            InRow(0, "sessionRenameInput")->hasActiveFocus(), TIMEOUT_MS);
        Type("x");
        ClickItem(RowItem(2));
        QTRY_COMPARE_WITH_TIMEOUT(PromptKind(), QString(), TIMEOUT_MS);
        QCOMPARE(Role(ViewRow(0), "title").toString(), ALPHA_TITLE);
    }

    // The delete button asks the question of the key, about its own row;
    // Cancel sends nothing, Delete sends the one command of the agent.
    void TheDeleteButtonAsksTheQuestionOfTheKey_data() {
        QTest::addColumn<bool>("confirm");
        QTest::newRow("cancel") << false;
        QTest::newRow("delete") << true;
    }

    void TheDeleteButtonAsksTheQuestionOfTheKey() {
        QFETCH(bool, confirm);
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        HoverRow(1);
        ClickItem(InRow(1, "sessionDelete"));
        QTRY_VERIFY_WITH_TIMEOUT(Asking(), TIMEOUT_MS);
        QVERIFY2(TextOf("sessionsQuestionTitle")
                     .startsWith("Delete \"" + BETA_TITLE + "\""),
                 qPrintable(TextOf("sessionsQuestionTitle")));
        QCOMPARE(CursorId(), ALPHA);
        QTRY_VERIFY_WITH_TIMEOUT(HasTheKeyboard("sessionsQuestionCancel"),
                                 TIMEOUT_MS);
        ClickItem(Part(confirm ? "sessionsQuestionButton"
                               : "sessionsQuestionCancel"));
        QTRY_VERIFY_WITH_TIMEOUT(!Asking(), TIMEOUT_MS);
        if (confirm) {
            QTRY_COMPARE_WITH_TIMEOUT(Commands(), QStringList{"rm " + BETA},
                                      TIMEOUT_MS);
        }
        Barrier();
        QCOMPARE(Commands(), confirm
                                 ? QStringList({"rm " + BETA, "stop " + GAMMA})
                                 : QStringList{"stop " + GAMMA});
    }
};

QTEST_MAIN(SessionsListKeysTest)
#include "sessions_list_keys_test.moc"
