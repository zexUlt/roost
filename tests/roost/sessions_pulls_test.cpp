// The pull requests of a session in the window (the plugin `pulls`):
// the mark in the row of the sessions list, and in the head of the terminal the
// button with the count and the worst state and the popup of the list (rows,
// keyboard, the command pulls.show). The real roostd with the real
// plugin, the state.json of a session with its pull requests and a fake `gh`
// first in the PATH of the daemon (never the real one); the window is
// helpers/sessions_window.hpp. A web address is not opened: the test takes the
// handler of the scheme https.

#include <QAccessible>
#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFontMetricsF>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QQmlExtensionPlugin>
#include <QQuickItem>
#include <QSaveFile>
#include <QTemporaryDir>
#include <QTest>
#include <QTimeZone>
#include <QUrl>

#include <memory>
#include <optional>

#include "helpers/scoped_env.hpp"
#include "helpers/sessions_window.hpp"
#include "helpers/snapshot.hpp"
#include "qml_api/roost_singleton.hpp"
#include "qml_api/theme.hpp"

using namespace roost;
using namespace roost::testing;

// The static plugins of the modules Roost.Api and Roost.Shell, linked into this
// executable.
Q_IMPORT_QML_PLUGIN(Roost_ApiPlugin)
Q_IMPORT_QML_PLUGIN(Roost_ShellPlugin)

namespace {

// What the window would open in a browser.
class UrlSink : public QObject {
    Q_OBJECT

public:
    QStringList Urls;

public slots:
    void Opened(const QUrl& url) { Urls.append(url.toString()); }
};

// The dark theme for the pictures: the test theme lays these tokens over the
// default ones.
const QByteArray DARK_THEME = R"({
    "windowBackground": "#11161c", "windowText": "#e6edf3",
    "controlBackground": "#1b222a", "inputBackground": "#151b22",
    "panelBackground": "#1a2129", "overlayBackground": "#f21a2129",
    "text": "#e6edf3", "textStrong": "#e6edf3",
    "textSecondary": "#a9b6c3", "textMuted": "#93a1b0",
    "accent": "#7fb0ff", "accentTint": "#1c2f4d",
    "selection": "#2a4a7a", "cursorFocused": "#1e2a3a",
    "cursorUnfocused": "#1a222b", "warning": "#e0b36a",
    "error": "#ff7b80", "canvas": "#11161c", "surface": "#1a2129",
    "line": "#2b3540", "selectedBackground": "#1c2f4d",
    "focus": "#7fb0ff", "primary": "#3d78d8",
    "primaryHover": "#4a86e8", "hoverBackground": "#212a34",
    "pressedBackground": "#2a3542", "codeBackground": "#232d38",
    "promptBackground": "#1c2f4d", "stateWorking": "#6fcf8a",
    "primaryText": "#ffffff", "terminalBackground": "#11161c",
    "terminalForeground": "#d6dde4"
})";

const QString PULL_URL = QStringLiteral("https://github.com/o/r/pull/12");

}  // namespace

class SessionsPullsTest : public SessionsWindow {
    Q_OBJECT

private:
    bool WriteFile(const QString& path, const QByteArray& content,
                   bool executable = false) {
        QFile file(path);
        if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate) ||
            file.write(content) < 0) {
            return false;
        }
        file.close();
        return !executable ||
               file.setPermissions(QFile::ReadOwner | QFile::WriteOwner |
                                   QFile::ExeOwner);
    }

    // The first session of the fixture has the pull request 12 with a failed
    // check among the children of its state.json (a second one, not a pull
    // request, is ignored); the daemon starts with the fake gh first in its
    // PATH.
    bool Prepare12() {
        QFile fake(QStringLiteral(FAKE_GH_PATH));
        if (!fake.open(QIODevice::ReadOnly) ||
            !QDir().mkpath(Dir_->filePath("bin")) ||
            !WriteFile(Dir_->filePath("bin/gh"), fake.readAll(), true)) {
            return false;
        }
        const QJsonObject pull{
            {"number", 12},
            {"state", "OPEN"},
            {"url", PULL_URL},
            {"reviewDecision", ""},
            {"statusCheckRollup",
             QJsonArray{QJsonObject{{"status", "COMPLETED"},
                                    {"conclusion", "FAILURE"}}}}};
        const QJsonObject state{
            {"children",
             QJsonArray{
                 QJsonObject{{"id", "12"}, {"href", PULL_URL}, {"kind", "pr"}},
                 QJsonObject{{"id", "x"},
                             {"href", "https://example.org/x"},
                             {"kind", "branch"}}}}};
        if (!QDir().mkpath(Work_->filePath("gh")) ||
            !WriteFile(Work_->filePath("gh/pr.12.json"),
                       QJsonDocument(pull).toJson()) ||
            !QDir().mkpath(Dir_->filePath("jobs/" + ALPHA)) ||
            !WriteFile(Dir_->filePath("jobs/" + ALPHA + "/state.json"),
                       QJsonDocument(state).toJson())) {
            return false;
        }
        return WriteFile(
            AgentsPath(),
            ReadFile(QStringLiteral(FIXTURES_DIR "/claude_agents.json")));
    }

    static QRectF SceneRect(QQuickItem* item) {
        return item == nullptr
                   ? QRectF()
                   : QRectF(item->mapToScene(QPointF(0, 0)), item->size());
    }

    // The mark of the failing pull request in the row of ALPHA, the buttons
    // of the row and their cover: with and without the pointer on the row,
    // none of them reaches the mark. `shown` is the text of the mark, `full`
    // the one a screen reader hears.
    void CheckTheMarkBesideTheButtons(const QString& shown, const QString& full,
                                      const QString& id = ALPHA) {
        QQuickItem* const mark = Mark(id);
        QVERIFY(mark != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(mark->isVisible(), TIMEOUT_MS);
        // "1 PR" alone is also the text before the checks are in: the
        // colour is what tells the state arrived, so it is waited for first.
        QTRY_COMPARE_WITH_TIMEOUT(mark->property("color").value<QColor>(),
                                  Singleton_->theme()->stateFailed(),
                                  TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(mark->property("text").toString(), shown,
                                  TIMEOUT_MS);
        // The full text is what a screen reader hears, with or without words.
        QAccessibleInterface* const accessible =
            QAccessible::queryAccessibleInterface(mark);
        QVERIFY(accessible != nullptr);
        QTRY_COMPARE_WITH_TIMEOUT(accessible->text(QAccessible::Name),
                                  "Pull requests " + full, TIMEOUT_MS);
        QQuickItem* const row = RowItem(static_cast<int>(Ids().indexOf(id)));
        QVERIFY(row != nullptr);
        const auto part = [&](const char* name) {
            return row->findChild<QQuickItem*>(name);
        };
        const auto checkApart = [&] {
            const QRectF markRect = SceneRect(mark);
            QVERIFY(!markRect.isEmpty());
            for (const char* name : {"sessionActionsCover", "sessionActions",
                                     "sessionRename", "sessionDelete"}) {
                const QRectF rect = SceneRect(part(name));
                QVERIFY2(!rect.isEmpty(), name);
                QVERIFY2(!rect.intersects(markRect), name);
                QVERIFY2(rect.right() <= markRect.left(), name);
            }
            // The mark stands at the right edge of the row, hovered or not.
            const QQuickItem* const edge = row;
            const qreal margin = edge->property("isUnread").toBool() ? 30 : 12;
            QCOMPARE(markRect.right(), SceneRect(row).right() - margin);
        };
        // No pointer on the row: no buttons, and the mark stays where it is.
        QTest::mouseMove(Window(),
                         QPoint(Window()->width() - 1, Window()->height() - 1));
        QTRY_VERIFY_WITH_TIMEOUT(!part("sessionActions")->isVisible(),
                                 TIMEOUT_MS);
        checkApart();
        if (QTest::currentTestFailed()) {
            return;
        }
        const QRectF placed = SceneRect(mark);
        QTest::mouseMove(Window(), row->mapToScene(QPointF(row->width() / 2,
                                                           row->height() / 2))
                                       .toPoint());
        QTRY_VERIFY_WITH_TIMEOUT(part("sessionActions")->isVisible(),
                                 TIMEOUT_MS);
        QVERIFY(part("sessionActionsCover")->isVisible());
        checkApart();
        if (QTest::currentTestFailed()) {
            return;
        }
        QCOMPARE(SceneRect(mark), placed);
        QCOMPARE(mark->property("text").toString(), shown);
    }

    QQuickItem* Mark(const QString& id) {
        QQuickItem* row = nullptr;
        const bool found = QTest::qWaitFor(
            [&] {
                row = RowItem(static_cast<int>(Ids().indexOf(id)));
                return row != nullptr;
            },
            TIMEOUT_MS);
        Q_UNUSED(found);
        return row == nullptr ? nullptr
                              : row->findChild<QQuickItem*>("sessionPull");
    }

    QQuickItem* PullsButton() {
        return PanelOf(TERMINAL)->findChild<QQuickItem*>("pullsButton");
    }

    // The chat of the terminal slot, which shows the session instead of the
    // terminal while `openInChat` is on.
    QQuickItem* ChatPanel() {
        return Slot(TERMINAL)->property("chatPanel").value<QQuickItem*>();
    }

    QQuickItem* ChatPullsButton() {
        return ChatPanel() == nullptr
                   ? nullptr
                   : ChatPanel()->findChild<QQuickItem*>("pullsButton");
    }

    QObject* ChatPullsPopup() {
        return ChatPanel() == nullptr
                   ? nullptr
                   : ChatPanel()->findChild<QObject*>("pullsPopup");
    }

    QQuickItem* TerminalItem() {
        return PanelOf(TERMINAL)->findChild<QQuickItem*>("terminal");
    }

    // The items called `name` under `item`, in the order of the tree: the
    // delegates of the popup are not QObject children of anything the test
    // can name.
    static void Collect(QQuickItem* item, const QString& name,
                        QList<QQuickItem*>& found) {
        for (QQuickItem* child : item->childItems()) {
            if (child->objectName() == name) {
                found.append(child);
            }
            Collect(child, name, found);
        }
    }

    QList<QQuickItem*> InWindow(const QString& name) {
        QList<QQuickItem*> found;
        Collect(Window()->contentItem(), name, found);
        return found;
    }

    QObject* PullsPopup() {
        return PanelOf(TERMINAL)->findChild<QObject*>("pullsPopup");
    }

    bool PopupOpen() {
        return PullsPopup() != nullptr &&
               PullsPopup()->property("opened").toBool();
    }

    // What the rows of the popup say, top to bottom.
    QStringList Rows() {
        QStringList summaries;
        for (QQuickItem* row : InWindow("pullRow")) {
            summaries.append(row->property("summary").toString());
        }
        return summaries;
    }

    // The list with the keyboard, else the first: the chat and the terminal
    // each have one.
    QQuickItem* PullsList() {
        const QList<QQuickItem*> lists = InWindow("pullsList");
        for (QQuickItem* list : lists) {
            if (list->hasActiveFocus()) {
                return list;
            }
        }
        return lists.isEmpty() ? nullptr : lists.first();
    }

    // The command as the palette runs it.
    void RunShowCommand() {
        const QFuture<rpc::Result> ran =
            Api_->Commands().RunByPerson(QStringLiteral("pulls.show"));
        QTRY_VERIFY_WITH_TIMEOUT(ran.isFinished(), TIMEOUT_MS);
    }

    // Gives the pulls backend the flags, as the manifest of a plugin that
    // starts it with them: the plugin directory of the case is a real one
    // that links what the built one has.
    bool PullsFlags(const QStringList& flags) {
        const QDir built(QStringLiteral(ROOST_PLUGINS_DIR "/pulls"));
        const QString link = Dir_->filePath("plugins/pulls");
        QFile::remove(link);
        if (!QDir().mkpath(link) ||
            !QFile::link(built.filePath("backend"), link + "/backend") ||
            !QFile::link(built.filePath("qml"), link + "/qml")) {
            return false;
        }
        QFile manifest(built.filePath("plugin.json"));
        if (!manifest.open(QIODevice::ReadOnly)) {
            return false;
        }
        QJsonObject json = QJsonDocument::fromJson(manifest.readAll()).object();
        QJsonObject backend = json.value("backend").toObject();
        QJsonArray command = backend.value("command").toArray();
        for (const QString& flag : flags) {
            command.append(flag);
        }
        backend.insert("command", command);
        json.insert("backend", backend);
        QSaveFile out(link + "/plugin.json");
        return out.open(QIODevice::WriteOnly) &&
               out.write(QJsonDocument(json).toJson()) >= 0 && out.commit();
    }

    // The pull request `number` of the repository `repo`, as `gh` prints it
    // (the fake looks it up by the number), and its entry among the children
    // of a state.json.
    QJsonObject PutPull(int number, const QString& repo, const QString& state,
                        const QJsonArray& rollup, const QString& review = {},
                        bool draft = false, const QString& mergedAt = {}) {
        const QString url =
            QString("https://github.com/o/%1/pull/%2").arg(repo).arg(number);
        const QJsonObject pull{
            {"number", number},
            {"title", QString("Title of %1").arg(number)},
            {"state", state},
            {"isDraft", draft},
            {"url", url},
            {"reviewDecision", review},
            {"mergedAt", mergedAt.isEmpty() ? QJsonValue() : mergedAt},
            {"statusCheckRollup", rollup}};
        WriteFile(Work_->filePath(QString("gh/pr.%1.json").arg(number)),
                  QJsonDocument(pull).toJson());
        return QJsonObject{
            {"id", QString::number(number)}, {"href", url}, {"kind", "pr"}};
    }

    // The first session has these pull requests among its children.
    bool Children(const QJsonArray& children, const QString& id = ALPHA) {
        QFile fake(QStringLiteral(FAKE_GH_PATH));
        if (!fake.open(QIODevice::ReadOnly) ||
            !QDir().mkpath(Dir_->filePath("bin")) ||
            !WriteFile(Dir_->filePath("bin/gh"), fake.readAll(), true) ||
            !QDir().mkpath(Dir_->filePath("jobs/" + id)) ||
            !WriteFile(
                Dir_->filePath("jobs/" + id + "/state.json"),
                QJsonDocument(QJsonObject{{"children", children}}).toJson())) {
            return false;
        }
        return WriteFile(
            AgentsPath(),
            ReadFile(QStringLiteral(FIXTURES_DIR "/claude_agents.json")));
    }

    static QJsonArray Failed() {
        return {
            QJsonObject{{"status", "COMPLETED"}, {"conclusion", "FAILURE"}}};
    }
    static QJsonArray Running() {
        return {QJsonObject{{"status", "IN_PROGRESS"}, {"conclusion", ""}}};
    }
    static QJsonArray Succeeded() {
        return {
            QJsonObject{{"status", "COMPLETED"}, {"conclusion", "SUCCESS"}}};
    }

    // Opens the session in the terminal, with the keyboard in the terminal.
    void ShowAlphaInTerminal() {
        TapRow(static_cast<int>(Ids().indexOf(ALPHA)));
        QTRY_VERIFY_WITH_TIMEOUT(TerminalItem() != nullptr, TIMEOUT_MS);
        TerminalItem()->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(TerminalItem()->hasActiveFocus(), TIMEOUT_MS);
    }

    // True when `item` is in the header of the layout (PanelHeader.qml) of the
    // slot: the button of a panel is a visual child of it.
    static bool InHeaderOf(const QQuickItem* slot, const QQuickItem* item) {
        const QQuickItem* header = slot->findChild<QQuickItem*>("panelHeader");
        return header != nullptr && header->isAncestorOf(item);
    }

    // The pointer on the terminal slot shows the close button of the layout
    // (the header of the slot); the button of the pull requests in the header
    // ends before it, with room between them.
    void TheCloseButtonOfTheLayoutIsBesideTheButton(QQuickItem* pulls) {
        QQuickItem* const slot = Slot(TERMINAL);
        QVERIFY(slot != nullptr && pulls != nullptr);
        QQuickItem* const close = slot->findChild<QQuickItem*>("panelClose");
        QVERIFY(close != nullptr);
        QVERIFY(InHeaderOf(slot, pulls));
        QTest::mouseMove(Window(), slot->mapToScene(QPointF(2, 2)).toPoint());
        QTest::mouseMove(Window(), slot->mapToScene(QPointF(slot->width() / 2,
                                                            slot->height() / 2))
                                       .toPoint());
        QTRY_VERIFY_WITH_TIMEOUT(close->isVisible(), TIMEOUT_MS);
        // The button may still be settling (full to compact by the room).
        const auto gap = [&] {
            return close->mapToScene(QPointF(0, 0)).x() -
                   pulls
                       ->mapRectToScene(
                           QRectF(0, 0, pulls->width(), pulls->height()))
                       .right();
        };
        QTRY_VERIFY2_WITH_TIMEOUT(gap() > 0, qPrintable(QString::number(gap())),
                                  TIMEOUT_MS);
    }

    // A click in the middle of the item once it is laid out: a button of a
    // header (PanelHeader) is in its place when each item of the header that
    // holds it is as big as the button (the layout of the header takes a
    // polish after the button is shown).
    static bool LaidOut(const QQuickItem* item) {
        const QRectF box = item->mapRectToScene(item->boundingRect());
        for (const QQuickItem* up = item->parentItem(); up != nullptr;
             up = up->parentItem()) {
            if (!up->mapRectToScene(up->boundingRect())
                     .adjusted(-0.5, -0.5, 0.5, 0.5)
                     .contains(box)) {
                return false;
            }
            if (up->objectName() == QLatin1String("panelHeader")) {
                break;
            }
        }
        return item->width() > 1;
    }

    void Click(QQuickItem* item) {
        QTRY_VERIFY_WITH_TIMEOUT(LaidOut(item), TIMEOUT_MS);
        QTest::mouseClick(
            Window(), Qt::LeftButton, Qt::NoModifier,
            item->mapToScene(QPointF(item->width() / 2, item->height() / 2))
                .toPoint());
    }

    // A plugin without a backend that declares itself a source of pull
    // requests; its document is written by the test (the window may).
    bool AddSource(const QString& id) {
        const QString dir = Dir_->filePath("plugins/" + id);
        return QDir().mkpath(dir) &&
               WriteFile(dir + "/plugin.json",
                         QJsonDocument(
                             QJsonObject{{"id", id},
                                         {"name", id},
                                         {"version", "0.1.0"},
                                         {"api", "0"},
                                         {"contributes",
                                          QJsonObject{{"pullsSource", true}}}})
                             .toJson());
    }

    QJsonObject SourcePull(int number, const QString& state,
                           const QString& checks) {
        return QJsonObject{
            {"number", number},
            {"repo", "team/proj"},
            {"title", QString("Review %1").arg(number)},
            {"state", state},
            {"draft", false},
            {"url",
             QString("https://review.example.com/review/%1").arg(number)},
            {"checks", checks},
            {"review", ""},
            {"status", "ok"}};
    }

    void PutSource(const QString& id, const QJsonObject& document) {
        const QFuture<rpc::Result> set = Api_->Store().Set(id, document);
        QTRY_VERIFY_WITH_TIMEOUT(set.isFinished(), TIMEOUT_MS);
    }

    // The lines of the problem text of the open popup, sorted (the order of
    // the sources is the order of plugins.list).
    QStringList ProblemLines() {
        const QList<QQuickItem*> lines = InWindow("pullsProblem");
        if (lines.size() != 1) {
            return {};
        }
        QStringList text =
            lines.first()->property("text").toString().split('\n');
        text.sort();
        return text;
    }

    std::unique_ptr<QTemporaryDir> Work_;
    std::unique_ptr<ScopedEnv> GhDir_;
    std::unique_ptr<UrlSink> Sink_;

private slots:
    void init() {
        Prepare();
        Work_ = std::make_unique<QTemporaryDir>();
        QVERIFY(Work_->isValid());
        QVERIFY(QDir().mkpath(Work_->filePath("gh")));
        GhDir_ = std::make_unique<ScopedEnv>("GH_FAKE_DIR",
                                             Work_->filePath("gh").toUtf8());
        Sink_ = std::make_unique<UrlSink>();
        QDesktopServices::setUrlHandler("https", Sink_.get(), "Opened");
    }

    void cleanup() {
        QDesktopServices::unsetUrlHandler("https");
        Sink_.reset();
        Teardown();
        GhDir_.reset();
        Work_.reset();
    }

    void TheRowOfASessionWithAPullRequestShowsTheCountAndAClickOpensTheList() {
        Boot(4, FAKE_CLAUDE, false, [this] { return Prepare12(); });
        QQuickItem* mark = Mark(ALPHA);
        QVERIFY(mark != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(mark->isVisible(), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(mark->property("text").toString(),
                                  "1 PR \u00b7 1 failing", TIMEOUT_MS);
        QCOMPARE(mark->property("color").value<QColor>(),
                 Singleton_->theme()->stateFailed());
        QAccessibleInterface* accessible =
            QAccessible::queryAccessibleInterface(mark);
        QVERIFY(accessible != nullptr);
        QCOMPARE(accessible->text(QAccessible::Name),
                 "Pull requests 1 PR \u00b7 1 failing");
        // Sessions in no git directory have none.
        for (const QString& id : {BETA, GAMMA, DELTA}) {
            QQuickItem* other = Mark(id);
            QVERIFY(other != nullptr);
            QVERIFY(!other->isVisible());
        }

        // The click opens the list under the mark, and not the browser.
        Click(mark);
        QTRY_COMPARE_WITH_TIMEOUT(Rows(), (QStringList{"#12, failing"}),
                                  TIMEOUT_MS);
        QVERIFY(Sink_->Urls.isEmpty());
        QQuickItem* popup = PullsList()->parentItem();
        const QRectF markRect =
            mark->mapRectToScene(QRectF(0, 0, mark->width(), mark->height()));
        const QRectF card = popup->mapRectToScene(
            QRectF(0, 0, popup->width(), popup->height()));
        QVERIFY(card.top() >= markRect.bottom());
        QVERIFY(qAbs(card.right() - markRect.right()) < 8);
    }

    // The mark is a button for the assistive technology: the role, and a press
    // that opens the list as the click does.
    void TheMarkIsAButtonThatAPressOpens() {
        Boot(4, FAKE_CLAUDE, false, [this] { return Prepare12(); });
        QQuickItem* mark = Mark(ALPHA);
        QVERIFY(mark != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(mark->isVisible(), TIMEOUT_MS);
        QAccessibleInterface* accessible =
            QAccessible::queryAccessibleInterface(mark);
        QVERIFY(accessible != nullptr);
        QCOMPARE(accessible->role(), QAccessible::Button);
        // A RoostButton of Roost.Api, not a label with a tap handler; it
        // takes no focus, the list keeps the keyboard.
        QCOMPARE(mark->property("variant").toString(), QString("quiet"));
        QCOMPARE(mark->property("focusPolicy").toInt(),
                 static_cast<int>(Qt::NoFocus));
        QAccessibleActionInterface* actions = accessible->actionInterface();
        QVERIFY(actions != nullptr);
        QVERIFY(actions->actionNames().contains(
            QAccessibleActionInterface::pressAction()));
        actions->doAction(QAccessibleActionInterface::pressAction());
        QTRY_COMPARE_WITH_TIMEOUT(Rows(), (QStringList{"#12, failing"}),
                                  TIMEOUT_MS);
        QVERIFY(Sink_->Urls.isEmpty());
    }

    // The mark is its text and nothing around it, as the Label it was: the
    // width is the advance of the text in `metaFont`, the right edge is the
    // margin of the row.
    void TheMarkIsAsWideAsItsTextAndStandsAtTheMarginOfTheRow() {
        Boot(4, FAKE_CLAUDE, false, [this] { return Prepare12(); });
        QQuickItem* mark = Mark(ALPHA);
        QVERIFY(mark != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(!mark->property("text").toString().isEmpty(),
                                 TIMEOUT_MS);
        const QFontMetricsF metrics(Singleton_->theme()->metaFont());
        const qreal textWidth =
            metrics.horizontalAdvance(mark->property("text").toString());
        QVERIFY2(qAbs(mark->width() - textWidth) <= 1.0,
                 qPrintable(QString::number(mark->width()) + " vs " +
                            QString::number(textWidth)));
        const qreal margin = mark->property("anchors")
                                 .value<QObject*>()
                                 ->property("rightMargin")
                                 .toReal();
        QCOMPARE(mark->x() + mark->width(),
                 mark->parentItem()->width() - margin);
    }

    // A wide list: the mark has its words, and the buttons of the hovered row
    // stay right of it.
    void TheMarkKeepsItsWordsInAWideListAndTheButtonsStandBesideIt() {
        Boot(4, FAKE_CLAUDE, false, [this] { return Prepare12(); });
        CheckTheMarkBesideTheButtons("1 PR \u00b7 1 failing",
                                     "1 PR \u00b7 1 failing");
    }

    // The list at its minimum width has no room for the words beside the
    // buttons: the mark drops them, its colour says the state, and the
    // buttons do not cover it. Whether the words fit depends on the font, so
    // the case first proves from the real geometry that they cannot: the row
    // is unread (the dot takes 14 px more) at the minimum width, and the
    // mark's own text is measured.
    void TheMarkOfANarrowListIsTheCountInTheColourOfTheWorstState() {
        QJsonArray children;
        for (int number = 100; number < 200; ++number) {
            children.append(PutPull(number, "r", "OPEN", Failed()));
        }
        // BETA is unread (the fake claude says it waits): its dot takes 14 px
        // more of the row.
        Boot(4, FAKE_CLAUDE, false, [&] {
            return QDir().mkpath(Dir_->filePath("config")) &&
                   WriteFile(Dir_->filePath("config/sessions.json"),
                             QJsonDocument(
                                 QJsonObject{
                                     {"version", 1},
                                     {"unread", QJsonArray{"claude/" + BETA}}})
                                 .toJson()) &&
                   Children(children, BETA);
        });
        QVERIFY(PanelOf(LIST)->property("minimumWidth").toInt() >= 200);
        // The least width of the list leaves a row that the words fit in on
        // some fonts: a larger font of the interface takes the room on all.
        const qreal base = Singleton_->theme()->defaultUiFont().pointSizeF();
        QVERIFY(base > 0);
        Singleton_->theme()->followFonts({{"uiFontSize", base * 1.5}});
        Window()->resize(Window()->width() / 6, Window()->height());
        // The window stops at the least width of its strip and panels, which
        // the font moves, so the list may stay above its own least (Linux):
        // the case waits for the narrow row itself below, not for a width.
        QQuickItem* const mark = Mark(BETA);
        QVERIFY(mark != nullptr);
        QQuickItem* const row = RowItem(static_cast<int>(Ids().indexOf(BETA)));
        QVERIFY(row != nullptr);
        // The lines of the row stand 36 px from the left and 12 from the right
        // (26 with the dot of an unread one); the short form is taken when
        // less than 60 px of the title is left beside the full mark and 8 px.
        const QString full = QStringLiteral("100 PR \u00b7 100 failing");
        const auto titleRoom = [&] {
            const qreal lines = row->width() - 36 -
                                (row->property("isUnread").toBool() ? 26 : 12);
            const QFontMetricsF metrics(mark->property("font").value<QFont>());
            return lines - metrics.horizontalAdvance(full) - 8;
        };
        QTRY_VERIFY_WITH_TIMEOUT(row->property("isUnread").toBool(),
                                 TIMEOUT_MS);
        QVERIFY2(QTest::qWaitFor([&] { return titleRoom() < 60; }, TIMEOUT_MS),
                 qPrintable("the full text fits: room for the title " +
                            QString::number(titleRoom()) + " px, row " +
                            QString::number(row->width()) + " px"));
        CheckTheMarkBesideTheButtons("100 PR", full, BETA);
    }

    void TheMarkCountsAllThePullRequestsAndNamesOnlyTheWorstTrouble() {
        QJsonArray children;
        children.append(PutPull(13, "r", "OPEN", Succeeded()));
        children.append(PutPull(14, "r", "OPEN", {}, {}, true));
        Boot(4, FAKE_CLAUDE, false, [&] { return Children(children); });
        QQuickItem* mark = Mark(ALPHA);
        QVERIFY(mark != nullptr);
        // Nothing in trouble: the count alone, in the quiet colour.
        QTRY_COMPARE_WITH_TIMEOUT(mark->property("text").toString(), "2 PR",
                                  TIMEOUT_MS);
        QCOMPARE(mark->property("color").value<QColor>(),
                 Singleton_->theme()->textSecondary());
    }

    void TheMarkNamesTheWorstTroubleWithItsCountAndItsColour() {
        QJsonArray children;
        children.append(PutPull(13, "r", "OPEN", Succeeded()));
        children.append(PutPull(94, "zet", "OPEN", Running()));
        children.append(
            PutPull(15, "r", "OPEN", Succeeded(), "CHANGES_REQUESTED"));
        children.append(PutPull(16, "r", "OPEN", Running()));
        Boot(4, FAKE_CLAUDE, false, [&] { return Children(children); });
        QQuickItem* mark = Mark(ALPHA);
        QVERIFY(mark != nullptr);
        // Changes requested outranks pending: one of four, not two.
        QTRY_COMPARE_WITH_TIMEOUT(mark->property("text").toString(),
                                  "4 PR \u00b7 1 changes", TIMEOUT_MS);
        QCOMPARE(mark->property("color").value<QColor>(),
                 Singleton_->theme()->attention());
    }

    // Narrow: the caption is the count alone and the failing mark (an icon)
    // says the rest.
    void ANarrowButtonWithAFailingPullRequestHasTheMarkAndTheCountOnly() {
        Boot(4, FAKE_CLAUDE, false, [this] { return Prepare12(); });
        TapRow(static_cast<int>(Ids().indexOf(ALPHA)));
        QTRY_VERIFY_WITH_TIMEOUT(
            PullsButton() != nullptr && PullsButton()->isVisible(), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(PullsButton()->property("caption").toString(),
                                  "1 \u00b7 1 failing", TIMEOUT_MS);
        auto* const failing =
            PullsButton()->findChild<QQuickItem*>("failingMark");
        QVERIFY(failing != nullptr);
        QVERIFY(!failing->isVisible());

        PullsButton()->setProperty("room", 10.0);
        QTRY_VERIFY_WITH_TIMEOUT(PullsButton()->property("narrow").toBool(),
                                 TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(PullsButton()->property("caption").toString(),
                                  "1", TIMEOUT_MS);
        QVERIFY(failing->isVisible());
    }

    // The button goes narrow exactly when its full caption does not fit its
    // room: the threshold is the width of the full button, not a number.
    // The header of the layout counts the controls of the panel (the button)
    // in the width at which it goes narrow and in its least width.
    void TheHeaderCountsTheButtonInItsWidths() {
        Boot(4, FAKE_CLAUDE, false, [this] { return Prepare12(); });
        TapRow(static_cast<int>(Ids().indexOf(ALPHA)));
        QTRY_VERIFY_WITH_TIMEOUT(
            PullsButton() != nullptr && PullsButton()->isVisible(), TIMEOUT_MS);
        QQuickItem* const header =
            Slot(TERMINAL)->findChild<QQuickItem*>("panelHeader");
        QVERIFY(header != nullptr && InHeaderOf(Slot(TERMINAL), PullsButton()));
        const auto number = [&](const char* name) {
            return header->property(name).toReal();
        };
        const qreal space = roost::Theme::space();
        QTRY_VERIFY_WITH_TIMEOUT(
            number("controlsWidth") > 0 &&
                number("controlsWidth") == PullsButton()->width(),
            TIMEOUT_MS);
        QCOMPARE(number("fullWidth"), number("fixedWidth") + space +
                                          number("controlsWidth") +
                                          number("fullButtonsWidth"));
        QCOMPARE(number("minimumWidth"), number("fixedWidth") + space +
                                             number("controlsWidth") +
                                             number("narrowButtonsWidth"));
        // The slot is not narrower than the header.
        QVERIFY(Slot(TERMINAL)->property("minimumWidth").toReal() >=
                number("minimumWidth"));
    }

    void TheButtonGoesNarrowWhenItsFullWidthDoesNotFit() {
        Boot(4, FAKE_CLAUDE, false, [this] { return Prepare12(); });
        TapRow(static_cast<int>(Ids().indexOf(ALPHA)));
        QTRY_VERIFY_WITH_TIMEOUT(
            PullsButton() != nullptr && PullsButton()->isVisible(), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(PullsButton()->property("caption").toString(),
                                  "1 · 1 failing", TIMEOUT_MS);
        const qreal full = PullsButton()->implicitWidth();

        PullsButton()->setProperty("room", full - 1);
        QTRY_VERIFY_WITH_TIMEOUT(PullsButton()->property("narrow").toBool(),
                                 TIMEOUT_MS);
        PullsButton()->setProperty("room", full);
        QTRY_VERIFY_WITH_TIMEOUT(!PullsButton()->property("narrow").toBool(),
                                 TIMEOUT_MS);
    }

    void
    TheButtonOfTheHeadShowsTheCountAndTheWorstStateAndIsAbsentWithoutPulls() {
        Boot(4, FAKE_CLAUDE, false, [this] { return Prepare12(); });
        QQuickItem* mark = Mark(ALPHA);
        QVERIFY(mark != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(mark->isVisible(), TIMEOUT_MS);

        TapRow(static_cast<int>(Ids().indexOf(ALPHA)));
        QTRY_VERIFY_WITH_TIMEOUT(
            PullsButton() != nullptr && PullsButton()->isVisible(), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(PullsButton()->property("full").toString(),
                                  "1 \u00b7 1 failing", TIMEOUT_MS);
        QCOMPARE(PullsButton()->property("caption").toString(),
                 "1 \u00b7 1 failing");

        // A session without one: no button, and the command does nothing.
        TapRow(static_cast<int>(Ids().indexOf(BETA)));
        QTRY_VERIFY_WITH_TIMEOUT(!PullsButton()->isVisible(), TIMEOUT_MS);
        RunShowCommand();
        QVERIFY(!PopupOpen());
        QVERIFY(Sink_->Urls.isEmpty());
    }

    void ThePopupListsTheRowsWorstFirstWithTheRepositoryWhenTheyDiffer() {
        QJsonArray children;
        auto add = [&children](const QJsonObject& child) {
            children.append(child);
        };
        add(PutPull(13, "r", "OPEN", Succeeded()));
        add(PutPull(14, "r", "OPEN", {}, {}, true));
        add(PutPull(94, "zet", "OPEN", Running()));
        add(PutPull(12, "r", "OPEN", Failed()));
        add(PutPull(15, "r", "OPEN", Succeeded(), "CHANGES_REQUESTED"));
        add(PutPull(16, "r", "OPEN", Succeeded()));
        Boot(4, FAKE_CLAUDE, false, [&] { return Children(children); });
        ShowAlphaInTerminal();
        QTRY_VERIFY_WITH_TIMEOUT(
            PullsButton() != nullptr && PullsButton()->isVisible() &&
                PullsButton()->property("full").toString() ==
                    "6 \u00b7 1 failing",
            TIMEOUT_MS);

        Click(PullsButton());
        QTRY_VERIFY_WITH_TIMEOUT(PopupOpen(), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(
            Rows(),
            (QStringList{
                "r#12 Title of 12, failing", "r#15 Title of 15, changes",
                "zet#94 Title of 94, pending", "r#16 Title of 16, passing",
                "r#13 Title of 13, passing", "r#14 Title of 14, draft"}),
            TIMEOUT_MS);
        // The popup opens below the button and ends at its right edge.
        QQuickItem* popup = PullsList()->parentItem();
        const QRectF button = PullsButton()->mapRectToScene(
            QRectF(0, 0, PullsButton()->width(), PullsButton()->height()));
        const QRectF card = popup->mapRectToScene(
            QRectF(0, 0, popup->width(), popup->height()));
        QVERIFY(card.top() >= button.bottom());
        QVERIFY(qAbs(card.right() - button.right()) < 8);
    }

    void TheCommandOpensTheListWithTheCursorOnTheFirstRowAndTheKeysDriveIt() {
        QJsonArray children;
        children.append(PutPull(12, "r", "OPEN", Failed()));
        children.append(PutPull(13, "r", "OPEN", Succeeded()));
        Boot(4, FAKE_CLAUDE, false, [&] { return Children(children); });
        ShowAlphaInTerminal();
        // Both have answered: the button says the worst of them.
        QTRY_VERIFY_WITH_TIMEOUT(
            PullsButton() != nullptr && PullsButton()->isVisible() &&
                PullsButton()->property("full").toString() ==
                    "2 \u00b7 1 failing",
            TIMEOUT_MS);

        // The key of the command, not only the command.
        Press(Qt::Key_O, Qt::ControlModifier | Qt::ShiftModifier);
        QTRY_VERIFY_WITH_TIMEOUT(PopupOpen(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(
            PullsList() != nullptr && PullsList()->hasActiveFocus(),
            TIMEOUT_MS);
        QCOMPARE(PullsList()->property("currentIndex").toInt(), 0);
        Press(Qt::Key_Down);
        QTRY_COMPARE_WITH_TIMEOUT(PullsList()->property("currentIndex").toInt(),
                                  1, TIMEOUT_MS);
        Press(Qt::Key_Down);
        QCOMPARE(PullsList()->property("currentIndex").toInt(), 1);
        Press(Qt::Key_Up);
        QTRY_COMPARE_WITH_TIMEOUT(PullsList()->property("currentIndex").toInt(),
                                  0, TIMEOUT_MS);
        Press(Qt::Key_Down);
        QTRY_COMPARE_WITH_TIMEOUT(PullsList()->property("currentIndex").toInt(),
                                  1, TIMEOUT_MS);

        // Enter opens the pull request of the row and closes the list; the
        // keyboard is back in the terminal.
        Press(Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(Sink_->Urls,
                                  QStringList{"https://github.com/o/r/pull/13"},
                                  TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!PopupOpen(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(TerminalItem()->hasActiveFocus(), TIMEOUT_MS);

        // Escape closes without opening, and the keyboard goes back too.
        RunShowCommand();
        QTRY_VERIFY_WITH_TIMEOUT(PopupOpen(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(PullsList()->hasActiveFocus(), TIMEOUT_MS);
        Press(Qt::Key_Escape);
        QTRY_VERIFY_WITH_TIMEOUT(!PopupOpen(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(TerminalItem()->hasActiveFocus(), TIMEOUT_MS);
        QCOMPARE(Sink_->Urls.size(), 1);
    }

    void
    TheChatThatTakesTheTerminalsPlaceHasTheButtonAndTheCommandOpensItsList() {
        QJsonArray children;
        children.append(PutPull(12, "r", "OPEN", Failed()));
        children.append(PutPull(13, "r", "OPEN", Succeeded()));
        Boot(4, FAKE_CLAUDE, false, [&] { return Children(children); });
        const QFuture<rpc::Result> patch = Api_->Store().Patch(
            "chat",
            QJsonObject{{"settings", QJsonObject{{"openInChat", true}}}});
        QTRY_VERIFY_WITH_TIMEOUT(patch.isFinished(), TIMEOUT_MS);
        TapRow(static_cast<int>(Ids().indexOf(ALPHA)));
        // The chat is what the slot shows; the terminal is hidden.
        QTRY_VERIFY_WITH_TIMEOUT(ChatPanel() != nullptr &&
                                     ChatPanel()->isVisible() &&
                                     !PanelOf(TERMINAL)->isVisible(),
                                 TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(
            ChatPullsButton() != nullptr && ChatPullsButton()->isVisible() &&
                ChatPullsButton()->property("full").toString() ==
                    "2 \u00b7 1 failing",
            TIMEOUT_MS);
        // In the header of the layout, beside the title and over the line and
        // the feed; the chat has no head of its own.
        QQuickItem* head =
            Slot(TERMINAL)->findChild<QQuickItem*>("panelHeader");
        QQuickItem* title =
            Slot(TERMINAL)->findChild<QQuickItem*>("panelHeaderTitle");
        QVERIFY(ChatPanel()->findChild<QQuickItem*>("chatHead") == nullptr);
        QQuickItem* line =
            ChatPanel()->findChild<QQuickItem*>("chatHeadSeparator");
        QQuickItem* feed = ChatPanel()->findChild<QQuickItem*>("chatFeed");
        QVERIFY(head != nullptr && title != nullptr && line != nullptr &&
                feed != nullptr);
        QVERIFY(head->isAncestorOf(ChatPullsButton()));
        QTRY_VERIFY_WITH_TIMEOUT(
            ChatPullsButton()->mapToScene(QPointF(0, 0)).y() +
                    ChatPullsButton()->height() <=
                line->mapToScene(QPointF(0, 0)).y(),
            TIMEOUT_MS);
        QVERIFY(line->mapToScene(QPointF(0, 1)).y() <=
                feed->mapToScene(QPointF(0, 0)).y());
        // The button takes the right end; the title stops before it.
        QTRY_VERIFY_WITH_TIMEOUT(
            title->mapToScene(QPointF(title->width(), 0)).x() <=
                ChatPullsButton()->mapToScene(QPointF(0, 0)).x(),
            TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(title->property("text").toString(),
                                  QStringLiteral("Fix the flaky test"),
                                  TIMEOUT_MS);

        // The key of the command opens the list of the chat, not the hidden
        // terminal's.
        Press(Qt::Key_O, Qt::ControlModifier | Qt::ShiftModifier);
        QTRY_VERIFY_WITH_TIMEOUT(
            ChatPullsPopup() != nullptr &&
                ChatPullsPopup()->property("opened").toBool(),
            TIMEOUT_MS);
        QCOMPARE(Rows().size(), 2);
        // The list has the keyboard, so that Escape reaches it.
        QTRY_VERIFY_WITH_TIMEOUT(
            PullsList() != nullptr && PullsList()->hasActiveFocus(),
            TIMEOUT_MS);
        Press(Qt::Key_Escape);
        QTRY_VERIFY_WITH_TIMEOUT(!ChatPullsPopup()->property("opened").toBool(),
                                 TIMEOUT_MS);

        // The button opens it too.
        Click(ChatPullsButton());
        QTRY_VERIFY_WITH_TIMEOUT(ChatPullsPopup()->property("opened").toBool(),
                                 TIMEOUT_MS);
    }

    void TheChatHeadIsDrawnInTheLightAndTheDarkThemeAndAtALargeFont_data() {
        QTest::addColumn<bool>("dark");
        QTest::addColumn<int>("fontSize");
        QTest::newRow("light") << false << 0;
        QTest::newRow("dark") << true << 0;
        QTest::newRow("large") << false << 26;
    }

    // The head of the chat with a title and the button, for a person to look
    // at (ROOST_TEST_SNAPSHOTS names the directory); the button stays in the
    // head and the head grows with the font.
    void TheChatHeadIsDrawnInTheLightAndTheDarkThemeAndAtALargeFont() {
        QFETCH(bool, dark);
        QFETCH(int, fontSize);
        std::optional<ScopedEnv> themeFile;
        if (dark) {
            QFile theme(Dir_->filePath("dark-theme.json"));
            QVERIFY(theme.open(QIODevice::WriteOnly));
            theme.write(DARK_THEME);
            theme.close();
            themeFile.emplace("ROOST_TEST_THEME_FILE",
                              Dir_->filePath("dark-theme.json").toUtf8());
        }
        QJsonArray children;
        children.append(PutPull(12, "r", "OPEN", Failed()));
        children.append(PutPull(13, "r", "OPEN", Succeeded()));
        Boot(4, FAKE_CLAUDE, false, [&] { return Children(children); });
        QJsonObject settings{{"theme", dark ? "test" : "default"}};
        if (fontSize > 0) {
            settings["uiFontSize"] = fontSize;
        }
        const QFuture<rpc::Result> set =
            Api_->Store().Set(QStringLiteral("settings"), settings);
        QTRY_VERIFY_WITH_TIMEOUT(set.isFinished(), TIMEOUT_MS);
        const QFuture<rpc::Result> patch = Api_->Store().Patch(
            "chat",
            QJsonObject{{"settings", QJsonObject{{"openInChat", true}}}});
        QTRY_VERIFY_WITH_TIMEOUT(patch.isFinished(), TIMEOUT_MS);
        TapRow(static_cast<int>(Ids().indexOf(ALPHA)));
        QTRY_VERIFY_WITH_TIMEOUT(
            ChatPanel() != nullptr && ChatPanel()->isVisible() &&
                ChatPullsButton() != nullptr &&
                ChatPullsButton()->isVisible() &&
                ChatPullsButton()->property("full").toString() ==
                    "2 \u00b7 1 failing",
            TIMEOUT_MS);
        QQuickItem* head =
            Slot(TERMINAL)->findChild<QQuickItem*>("panelHeader");
        QQuickItem* title =
            Slot(TERMINAL)->findChild<QQuickItem*>("panelHeaderTitle");
        QVERIFY(head != nullptr && title != nullptr);
        QTRY_COMPARE_WITH_TIMEOUT(title->property("text").toString(),
                                  QStringLiteral("Fix the flaky test"),
                                  TIMEOUT_MS);
        // The head holds the button and the title whole.
        QTRY_VERIFY_WITH_TIMEOUT(
            head->height() >= ChatPullsButton()->height() &&
                head->height() >= title->implicitHeight() &&
                ChatPullsButton()->mapToItem(head, QPointF(0, 0)).x() >= 0 &&
                title->height() > 0,
            TIMEOUT_MS);
        TheCloseButtonOfTheLayoutIsBesideTheButton(ChatPullsButton());
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(testing::SaveSnapshot(
            Window(), dark ? "dark" : (fontSize > 0 ? "large" : "light")));
    }

    void TheTerminalHeadHasTheButtonAndTheCloseButtonBesideIt_data() {
        QTest::addColumn<bool>("dark");
        QTest::newRow("light") << false;
        QTest::newRow("dark") << true;
    }

    // The head of the terminal with the button of the pull requests and the
    // close button of the layout shown, for a person to look at.
    void TheTerminalHeadHasTheButtonAndTheCloseButtonBesideIt() {
        QFETCH(bool, dark);
        std::optional<ScopedEnv> themeFile;
        if (dark) {
            QFile theme(Dir_->filePath("dark-theme.json"));
            QVERIFY(theme.open(QIODevice::WriteOnly));
            theme.write(DARK_THEME);
            theme.close();
            themeFile.emplace("ROOST_TEST_THEME_FILE",
                              Dir_->filePath("dark-theme.json").toUtf8());
        }
        Boot(4, FAKE_CLAUDE, false, [this] { return Prepare12(); });
        const QFuture<rpc::Result> set = Api_->Store().Set(
            QStringLiteral("settings"),
            QJsonObject{{"theme", dark ? "test" : "default"}});
        QTRY_VERIFY_WITH_TIMEOUT(set.isFinished(), TIMEOUT_MS);
        TapRow(static_cast<int>(Ids().indexOf(ALPHA)));
        QTRY_VERIFY_WITH_TIMEOUT(
            PullsButton() != nullptr && PullsButton()->isVisible(), TIMEOUT_MS);
        TheCloseButtonOfTheLayoutIsBesideTheButton(PullsButton());
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(testing::SaveSnapshot(Window(), dark ? "dark" : "light"));
    }

    // The chat that was answered in the terminal is hidden; the key opens the
    // list of the terminal that is shown, and the hidden chat declines.
    void TheHiddenChatDeclinesTheCommandAndTheTerminalOpensItsList() {
        QJsonArray children;
        children.append(PutPull(12, "r", "OPEN", Failed()));
        Boot(4, FAKE_CLAUDE, false, [&] { return Children(children); });
        const QFuture<rpc::Result> patch = Api_->Store().Patch(
            "chat",
            QJsonObject{{"settings", QJsonObject{{"openInChat", true}}}});
        QTRY_VERIFY_WITH_TIMEOUT(patch.isFinished(), TIMEOUT_MS);
        TapRow(static_cast<int>(Ids().indexOf(ALPHA)));
        QTRY_VERIFY_WITH_TIMEOUT(
            ChatPanel() != nullptr && ChatPanel()->isVisible(), TIMEOUT_MS);
        QMetaObject::invokeMethod(ChatPanel(), "answerInTerminal");
        QTRY_VERIFY_WITH_TIMEOUT(
            PanelOf(TERMINAL)->isVisible() && !ChatPanel()->isVisible() &&
                PullsButton() != nullptr && PullsButton()->isVisible(),
            TIMEOUT_MS);
        Press(Qt::Key_O, Qt::ControlModifier | Qt::ShiftModifier);
        QTRY_VERIFY_WITH_TIMEOUT(PopupOpen(), TIMEOUT_MS);
        // The handlers answer in the same call, so the terminal's list being
        // open means the chat's has had its turn.
        QVERIFY(!ChatPullsPopup()->property("opened").toBool());
    }

    void TheListClosesWhenTheSessionLosesItsLastPullRequest() {
        QJsonArray children;
        children.append(PutPull(12, "r", "OPEN", Failed()));
        Boot(4, FAKE_CLAUDE, false, [&] { return Children(children); });
        ShowAlphaInTerminal();
        QTRY_VERIFY_WITH_TIMEOUT(
            PullsButton() != nullptr && PullsButton()->isVisible(), TIMEOUT_MS);
        Click(PullsButton());
        QTRY_VERIFY_WITH_TIMEOUT(PopupOpen(), TIMEOUT_MS);

        QVERIFY(Children({}));
        QTRY_VERIFY_WITH_TIMEOUT(!PullsButton()->isVisible(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!PopupOpen(), TIMEOUT_MS);
    }

    void AMergedPullRequestIsListedWithinTheGraceAndOneBeyondItIsNot() {
        // The grace is an hour: the one merged just now is within it, the one
        // merged two hours ago is beyond it. No time passes in the test.
        const QString now =
            QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
        const QString old =
            QDateTime::currentDateTimeUtc().addSecs(-7200).toString(
                Qt::ISODate);
        QJsonArray children;
        children.append(PutPull(12, "r", "OPEN", Failed()));
        children.append(PutPull(15, "r", "MERGED", {}, {}, false, now));
        children.append(PutPull(16, "r", "MERGED", {}, {}, false, old));
        QVERIFY(PullsFlags({"--grace-ms", "3600000", "--interval-ms", "300",
                            "--min-age-ms", "1"}));
        Boot(4, FAKE_CLAUDE, false, [&] { return Children(children); });
        ShowAlphaInTerminal();
        QTRY_VERIFY_WITH_TIMEOUT(
            PullsButton() != nullptr &&
                PullsButton()->property("full").toString() ==
                    "2 \u00b7 1 failing",
            TIMEOUT_MS);
        // The old one was answered for (gh.log has its end), and a later
        // answer for another pull request is the barrier after it.
        QTRY_VERIFY_WITH_TIMEOUT(
            ReadFile(Work_->filePath("gh/gh.log")).contains("-16\n"),
            TIMEOUT_MS);
        PutPull(12, "r", "OPEN", Succeeded());
        Click(PullsButton());
        QTRY_VERIFY_WITH_TIMEOUT(PopupOpen(), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Rows(),
                                  (QStringList{"#12 Title of 12, passing",
                                               "#15 Title of 15, merged"}),
                                  TIMEOUT_MS);
    }

    void WhileGhIsSlowTheButtonHasTheCountAndTheRowSaysLoading() {
        QJsonArray children;
        children.append(PutPull(12, "r", "OPEN", Failed()));
        QVERIFY(WriteFile(Work_->filePath("gh/hold.12"), ""));
        Boot(4, FAKE_CLAUDE, false, [&] { return Children(children); });
        ShowAlphaInTerminal();
        QTRY_VERIFY_WITH_TIMEOUT(
            PullsButton() != nullptr && PullsButton()->isVisible(), TIMEOUT_MS);
        QCOMPARE(PullsButton()->property("full").toString(), "1");
        Click(PullsButton());
        QTRY_VERIFY_WITH_TIMEOUT(PopupOpen(), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Rows(), (QStringList{"#12, loading\u2026"}),
                                  TIMEOUT_MS);
        // No problem to report: gh has not failed.
        for (QQuickItem* line : InWindow("pullsProblem")) {
            QVERIFY(!line->isVisible());
        }
        // Enter opens the link before gh answers.
        Press(Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(Sink_->Urls,
                                  QStringList{"https://github.com/o/r/pull/12"},
                                  TIMEOUT_MS);

        // gh answers: the real state comes in place of the word.
        QVERIFY(QFile::remove(Work_->filePath("gh/hold.12")));
        QTRY_COMPARE_WITH_TIMEOUT(PullsButton()->property("full").toString(),
                                  "1 \u00b7 1 failing", TIMEOUT_MS);
        RunShowCommand();
        QTRY_VERIFY_WITH_TIMEOUT(PopupOpen(), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(
            Rows(), (QStringList{"#12 Title of 12, failing"}), TIMEOUT_MS);
    }

    void WhenGhIsNotLoggedInTheRowsHaveNoStateAndThePopupSaysWhy() {
        QJsonArray children;
        children.append(
            QJsonObject{{"id", "12"}, {"href", PULL_URL}, {"kind", "pr"}});
        QVERIFY(WriteFile(Work_->filePath("gh/fail.12"),
                          "To get started with GitHub CLI, please run:  gh "
                          "auth login\n"));
        Boot(4, FAKE_CLAUDE, false, [&] { return Children(children); });
        ShowAlphaInTerminal();
        // The button has the count although no pull request has a state.
        QTRY_VERIFY_WITH_TIMEOUT(
            PullsButton() != nullptr && PullsButton()->isVisible(), TIMEOUT_MS);
        QCOMPARE(PullsButton()->property("full").toString(), "1");
        Click(PullsButton());
        QTRY_VERIFY_WITH_TIMEOUT(PopupOpen(), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Rows(), (QStringList{"#12, unknown"}),
                                  TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(
            [&] {
                const QList<QQuickItem*> lines = InWindow("pullsProblem");
                return lines.size() == 1 && lines.first()->isVisible() &&
                       lines.first()->property("text").toString() ==
                           "gh is not logged in: run gh auth login";
            }(),
            TIMEOUT_MS);
        Press(Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(Sink_->Urls, QStringList{PULL_URL},
                                  TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!PopupOpen(), TIMEOUT_MS);

        // The list opened from the row of the session says why as well.
        QQuickItem* mark = Mark(ALPHA);
        QVERIFY(mark != nullptr);
        Click(mark);
        QTRY_VERIFY_WITH_TIMEOUT(
            [&] {
                const QList<QQuickItem*> lines = InWindow("pullsProblem");
                return lines.size() == 1 && lines.first()->isVisible() &&
                       lines.first()->property("text").toString() ==
                           "gh is not logged in: run gh auth login";
            }(),
            TIMEOUT_MS);
    }

    void TwoSourcesGiveTheMarkTheirPullRequestsOfTheSameSession() {
        QJsonArray children;
        children.append(PutPull(13, "r", "OPEN", Succeeded()));
        Boot(4, FAKE_CLAUDE, false,
             [&] { return Children(children) && AddSource("othersource"); });
        QQuickItem* mark = Mark(ALPHA);
        QVERIFY(mark != nullptr);
        QTRY_COMPARE_WITH_TIMEOUT(mark->property("text").toString(), "1 PR",
                                  TIMEOUT_MS);
        PutSource(
            "othersource",
            {{"pulls",
              QJsonObject{{"claude/" + ALPHA,
                           QJsonArray{SourcePull(77, "open", "failing")}}}}});
        // Counted over both, the worst over both.
        QTRY_COMPARE_WITH_TIMEOUT(mark->property("text").toString(),
                                  "2 PR · 1 failing", TIMEOUT_MS);
    }

    void ASourceWithAnotherUrlShapeNamesTheRepositoryByItsRepoField() {
        QJsonArray children;
        children.append(PutPull(13, "r", "OPEN", Succeeded()));
        Boot(4, FAKE_CLAUDE, false,
             [&] { return Children(children) && AddSource("othersource"); });
        ShowAlphaInTerminal();
        // No `repo`: the label comes from the address.
        QJsonObject noRepo = SourcePull(94, "open", "failing");
        noRepo.remove("repo");
        noRepo["url"] = "https://github.com/o/zet/pull/94";
        PutSource("othersource",
                  {{"pulls",
                    QJsonObject{{"claude/" + ALPHA,
                                 QJsonArray{SourcePull(77, "open", "failing"),
                                            noRepo}}}}});
        QTRY_VERIFY_WITH_TIMEOUT(
            PullsButton() != nullptr &&
                PullsButton()->property("full").toString().startsWith("3"),
            TIMEOUT_MS);
        Click(PullsButton());
        QTRY_COMPARE_WITH_TIMEOUT(Rows(),
                                  (QStringList{"zet#94 Review 94, failing",
                                               "proj#77 Review 77, failing",
                                               "r#13 Title of 13, passing"}),
                                  TIMEOUT_MS);
    }

    void OnePullRequestOfTwoSourcesCountsOnce() {
        QJsonArray children;
        children.append(PutPull(13, "r", "OPEN", Succeeded()));
        Boot(4, FAKE_CLAUDE, false,
             [&] { return Children(children) && AddSource("othersource"); });
        QQuickItem* mark = Mark(ALPHA);
        QVERIFY(mark != nullptr);
        QTRY_COMPARE_WITH_TIMEOUT(mark->property("text").toString(), "1 PR",
                                  TIMEOUT_MS);
        // The address of the pull request 13 of `pulls`, one more of its
        // own, and a value that is not a list under another key.
        QJsonObject same = SourcePull(13, "open", "passing");
        same["url"] = "https://github.com/o/r/pull/13";
        PutSource(
            "othersource",
            {{"pulls",
              QJsonObject{{"claude/" + ALPHA,
                           QJsonArray{same, SourcePull(77, "open", "passing")}},
                          {"claude/other", "not a list"}}}});
        // 13 counts once; "3 PR" means no dedupe.
        QTRY_COMPARE_WITH_TIMEOUT(mark->property("text").toString(), "2 PR",
                                  TIMEOUT_MS);
    }

    void EveryProblemOfTheSourcesIsALineOfItsOwn() {
        QJsonArray children;
        children.append(
            QJsonObject{{"id", "12"}, {"href", PULL_URL}, {"kind", "pr"}});
        QVERIFY(WriteFile(Work_->filePath("gh/fail.12"),
                          "To get started with GitHub CLI, please run:  gh "
                          "auth login\n"));
        Boot(4, FAKE_CLAUDE, false,
             [&] { return Children(children) && AddSource("othersource"); });
        ShowAlphaInTerminal();
        PutSource("othersource",
                  {{"pulls", QJsonObject{}},
                   {"problem", "the review tool is not logged in"}});
        QTRY_VERIFY_WITH_TIMEOUT(
            PullsButton() != nullptr && PullsButton()->isVisible(), TIMEOUT_MS);
        Click(PullsButton());
        const QStringList both{"gh is not logged in: run gh auth login",
                               "the review tool is not logged in"};
        QTRY_COMPARE_WITH_TIMEOUT(ProblemLines(), both, TIMEOUT_MS);
    }
};

QTEST_MAIN(SessionsPullsTest)
#include "sessions_pulls_test.moc"
