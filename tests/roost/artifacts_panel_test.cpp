// The panel artifacts.view of the plugin artifacts (plugins/artifacts/qml/
// ArtifactsPanel.qml): the real built plugin and its module RoostArtifacts, the
// real window with the sessions list beside the panel (the panel's `session`
// is linked to the list), the real roostd. The agent is `fixchat`, whose
// backend is tests/helpers/fixture_backend: it answers fixchat.files.open from
// files.json and records the calls in files.calls; the event
// fixchat.files.<session>.changed is published through its command
// fixture.notify. The payload is what the backend of Claude sends
// (plugins/claude/backend/files_sessions.cpp, ToJson): {files: [{path, mtime
// in ms, size, kind: "plan" only for a plan, result: true only for a result
// (a plan always is one)}]}. The files are in a temporary
// directory, which is the cwd of the sessions. Every warning fails a case.

#include <QAbstractTextDocumentLayout>
#include <QClipboard>
#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFontInfo>
#include <QFontMetricsF>
#include <QGuiApplication>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQmlExpression>
#include <QQmlExtensionPlugin>
#include <QQmlIncubator>
#include <QQmlProperty>
#include <QQuickItem>
#include <QQuickTextDocument>
#include <QQuickWindow>
#include <QSet>
#include <QSignalSpy>
#include <QTcpServer>
#include <QTemporaryDir>
#include <QTest>
#include <QTextBlock>
#include <QTextDocument>
#include <QTextLayout>

#include <memory>
#include <optional>

#include "helpers/chat_fixture.hpp"
#include "helpers/layout_window.hpp"
#include "helpers/scoped_env.hpp"
#include "helpers/snapshot.hpp"
#include "qml_api/theme.hpp"

using namespace roost;
using namespace roost::testing;

Q_IMPORT_QML_PLUGIN(Roost_ApiPlugin)
Q_IMPORT_QML_PLUGIN(Roost_ShellPlugin)

namespace {

const QString ARTIFACTS = QStringLiteral("artifacts.view");
const QString ONE = QStringLiteral("fc-1");
const QString TWO = QStringLiteral("fc-2");
const QString EVENT_ONE = QStringLiteral("fixchat.files.fc-1.changed");
const QString EVENT_TWO = QStringLiteral("fixchat.files.fc-2.changed");

// The least GIF there is: one transparent pixel.
const QByteArray TINY_GIF = QByteArray::fromHex(
    "47494638396101000100800000000000ffffff21f90401000000002c00000000010001"
    "00000202440100"
    "3b");

const QByteArray SVG =
    "<svg xmlns='http://www.w3.org/2000/svg' width='120' height='80'>"
    "<rect width='120' height='80' fill='#3d78d8'/>"
    "<circle cx='60' cy='40' r='24' fill='#ffffff'/></svg>";

const QByteArray MARKDOWN =
    "# Release notes\n\n"
    "The **backup** job now runs nightly.\n\n"
    "- Config is read from `settings.toml`\n"
    "- Old archives are pruned after 30 days\n\n"
    "```\nmake release\n```\n";

// A plan with a table: its cells and borders make the text of the viewer more
// than 64 nodes of the scene graph, the threshold at which the renderer makes
// the text a batch root of its own.
const QByteArray MARKDOWN_TABLE = [] {
    QByteArray text = "# Plan\n\n| Step | File | State |\n|---|---|---|\n";
    for (int row = 0; row < 20; ++row) {
        text += "| " + QByteArray::number(row) + " | `src/part_" +
                QByteArray::number(row) + ".cpp` | **done** |\n";
    }
    return text;
}();

const QByteArray LOG_TEXT =
    "2025-10-09T12:00:00 start\n2025-10-09T12:00:01 step one done\n"
    "2025-10-09T12:00:02 finished\n";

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
    "pressedBackground": "#2a3542", "codeBackground": "#232d38", "promptBackground": "#1c2f4d",
    "controlBorder": "#6b7a89", "divider": "#2b3540",
    "stateWorking": "#6fcf8a",
    "primaryText": "#ffffff", "terminalBackground": "#11161c",
    "terminalForeground": "#d6dde4"
})";

// A document with everything the viewer draws.
const QByteArray DOCUMENT =
    "# Backup report\n\n"
    "The last five backups were started by hand. Two were missed, and the "
    "archive grew by a third in a month, so the next one is not going to fit "
    "into the hour that the job has at night unless something changes.\n\n"
    "## What takes the time\n\n"
    "- Attachments are packed again on every run, changed or not.\n"
    "- `archive.cpp` compresses in one thread.\n\n"
    "| Run | Time | Size |\n|---|---|---|\n| 2 Dec | 4 min | 1.1 GB |\n"
    "| 9 Dec | 6 min | 1.3 GB |\n\n"
    "![Time of a run](chart.png)\n\n"
    "## How to check\n\n"
    "Run the command below and compare the sizes. The steps are in the "
    "[setup guide](guide.md).\n\n"
    "```sh\nif notes backup --dry-run; then echo \"ok\"; fi\n```\n\n"
    "```\nno language here\n```\n";

// A picture filled with a gradient, so that a screenshot shows a picture.
bool SavePicture(const QString& path, int width, int height) {
    QImage image(width, height, QImage::Format_RGB32);
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            image.setPixel(x, y, qRgb(x * 255 / width, y * 255 / height, 160));
        }
    }
    return image.save(path);
}

bool WriteFile(const QString& path, const QByteArray& content) {
    QFile file(path);
    return QDir().mkpath(QFileInfo(path).absolutePath()) &&
           file.open(QIODevice::WriteOnly) &&
           file.write(content) == content.size();
}

// What the backend sends for a file of the case.
// The backend sends canonical paths, the cwd of a session may be a symlink.
QJsonObject Entry(const QString& path, qint64 mtime, bool plan = false,
                  const QString& jobPath = {}) {
    QJsonObject entry{{"path", QFileInfo(path).canonicalFilePath()},
                      {"mtime", mtime},
                      {"size", QFileInfo(path).size()}};
    if (plan) {
        entry.insert("kind", "plan");
        entry.insert("result", true);
    }
    if (!jobPath.isEmpty()) {
        entry.insert("kind", "job");
        entry.insert("jobPath", jobPath);
    }
    return entry;
}

// The entry of a file that a reply names.
QJsonObject Result(QJsonObject entry) {
    entry.insert("result", true);
    return entry;
}

// What fixchat.files.open answers, as files.json says it.
// With a gate the answer is held until that file exists.
QJsonObject OpenAnswer(const QJsonObject& answer, const QString& gate = {}) {
    QJsonObject open;
    open.insert("result", answer);
    if (!gate.isEmpty()) {
        open.insert("holdUntilFile", gate);
    }
    QJsonObject all;
    all.insert("open", open);
    return all;
}

QJsonObject Files(const QJsonArray& entries) { return {{"files", entries}}; }

// What the window would open in the file manager or the default app: the
// handler of the scheme file.
class UrlSink : public QObject {
    Q_OBJECT

public:
    QStringList Urls;

    UrlSink() { QDesktopServices::setUrlHandler("file", this, "Opened"); }
    ~UrlSink() override { QDesktopServices::unsetUrlHandler("file"); }

public slots:
    void Opened(const QUrl& url) { Urls.append(url.toLocalFile()); }
};

// What a click on a link would hand to the system, by the handlers of these
// schemes: nothing is opened for real.
class LinkSink : public QObject {
    Q_OBJECT

public:
    QStringList Urls;
    static constexpr const char* SCHEMES[] = {
        "file", "http", "https", "mailto", "smb", "vscode", "javascript"};

    LinkSink() {
        for (const char* scheme : SCHEMES) {
            QDesktopServices::setUrlHandler(scheme, this, "Opened");
        }
    }
    ~LinkSink() override {
        for (const char* scheme : SCHEMES) {
            QDesktopServices::unsetUrlHandler(scheme);
        }
    }

public slots:
    void Opened(const QUrl& url) {
        Urls.append(url.isLocalFile() ? url.toLocalFile() : url.toString());
    }
};

// Words enough for the document to scroll.
QByteArray LongReport() {
    QByteArray text = "# Report\n\n";
    for (int i = 0; i < 60; ++i) {
        text += "Paragraph number " + QByteArray::number(i) + ".\n\n";
    }
    return text;
}

// A table that no column holds: six columns of pictures at 30% each.
QByteArray WideTable() {
    QByteArray head = "|";
    QByteArray rule = "|";
    QByteArray row = "|";
    for (int i = 0; i < 6; ++i) {
        head += " Run " + QByteArray::number(i) + " |";
        rule += "---|";
        row += " ![run](chart.png) |";
    }
    return head + " Where |\n" + rule + "---|\n" + row +
           " [far](https://example.com/far) |\n";
}

// Two pictures beside a text: they share the column.
const QByteArray PICTURE_TABLE =
    "| Before | After | Where |\n|---|---|---|\n"
    "| ![before](chart.png) | ![after](chart.png) | the nightly job |\n";

// The neighbours that a viewer keeps apart, the report of the mockup with the
// rest of the cases.
const QByteArray NEIGHBOURS =
    "## What takes the time\n\n"
    "- Attachments are packed again on every run.\n"
    "    - nested: every file, changed or not\n"
    "        1. and every archive\n"
    "- `archive.cpp` compresses in one thread.\n\n"
    "| Run | Time | Size |\n|---|---|---|\n| 2 Dec | 4 min | 1.1 GB |\n"
    "| 9 Dec | 6 min | 1.3 GB |\n\n"
    "After the table.\n\n"
    "- the item before a picture\n\n"
    "![Time of a run](chart.png)\n\n"
    "![A chart that is not there](http://example.com/chart.png)\n\n"
    "```sh\nnotes backup --dry-run\n```\n\n"
    "- the item after the code\n";

// The key of artifacts.filter: Cmd+F on macOS (Qt: Control), Ctrl+Shift+F
// elsewhere.
#ifdef Q_OS_MACOS
constexpr Qt::KeyboardModifiers FILTER_MODIFIERS = Qt::ControlModifier;
#else
constexpr Qt::KeyboardModifiers FILTER_MODIFIERS =
    Qt::ControlModifier | Qt::ShiftModifier;
#endif

}  // namespace

class ArtifactsPanelTest : public LayoutWindow {
    Q_OBJECT

public slots:
    // The names of the files the panel has now.
    void RememberFiles() {
        for (const QVariant& file : Panel()->property("files").toList()) {
            Seen_.append(file.toMap().value("name").toString());
        }
    }

private:
    QStringList Seen_;
    std::optional<ScopedEnv> Home_;
    std::optional<ScopedEnv> Socket_;
    std::optional<ScopedEnv> Config_;

    QString PluginDir() const { return Dir_->filePath("plugins/fixchat"); }
    // The cwd of the sessions: `work`, or the name a case gives it.
    QString WorkName_ = QStringLiteral("work");
    QString Work(const QString& name = {}) const {
        return QDir(Dir_->filePath(WorkName_)).filePath(name);
    }

    // The list, the panel linked to it and, with `terminal`, a terminal that
    // the list feeds.
    Layout MakeLayout(bool terminal, int listPx) {
        LayoutNode list;
        list.Instance = "list";
        list.Panel = LIST;
        LayoutNode artifacts;
        artifacts.Instance = "artifacts";
        artifacts.Panel = ARTIFACTS;
        artifacts.Links.insert(
            "session", {.From = "list", .Output = "selected", .Problem = {}});
        Layout layout;
        layout.Root.Kind = ELayoutNodeKind::Split;
        layout.Root.Horizontal = true;
        layout.Root.Children = {std::move(list), std::move(artifacts)};
        layout.Root.Sizes = {LayoutSize::Px(listPx), LayoutSize::Rest()};
        if (terminal) {
            LayoutNode shell;
            shell.Instance = "terminal";
            shell.Panel = "terminal.view";
            shell.Links.insert(
                "session",
                {.From = "list", .Output = "selected", .Problem = {}});
            layout.Root.Children.push_back(std::move(shell));
            layout.Root.Sizes.push_back(LayoutSize::Rest());
        }
        return layout;
    }

    // The window with the list and the panel linked to it; the sessions of
    // the fixture are listed with the cwd of the case. `answer` is what
    // fixchat.files.open answers.
    // With `terminal` the layout is the list, the panel and a terminal that
    // the list feeds.
    void Boot(const QJsonObject& answer, bool terminal = false,
              const QString& gate = {}) {
        FailOnWarnings();
        // The answer is there before the window: the list selects a session
        // at once, and the panel opens it.
        SessionsWindow::Boot(6, FAKE_CLAUDE, false, [this, &answer, &gate] {
            return WriteChatAgent(PluginDir(), "fixchat", {ONE, TWO}, true,
                                  Work()) &&
                   WriteChatAnswers(PluginDir(), OpenAnswer(answer, gate),
                                    "files");
        });
        if (QTest::currentTestFailed()) {
            return;
        }
        Shell_->SetLayout(MakeLayout(terminal, 240));
        QTRY_VERIFY_WITH_TIMEOUT(
            PanelByInstance("list") != nullptr && Panel() != nullptr,
            TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(
            Panel()->width() > 300 && Panel()->height() > 200, TIMEOUT_MS);
    }

    QList<QJsonObject> Calls(const QString& verb) const {
        return ChatCalls(PluginDir(), verb, "files");
    }

    void Publish(const QJsonObject& payload) {
        QVERIFY(PublishFromBackend(*Api_, EVENT_ONE, payload));
    }

    // The list opens the session: the panel gets it through its link.
    void Select(const QString& id) {
        const QFuture<rpc::Result> run = Api_->Commands().Run(
            "sessions.open", QJsonObject{{"agent", "fixchat"}, {"id", id}});
        QTRY_VERIFY_WITH_TIMEOUT(run.isFinished(), TIMEOUT_MS);
        QVERIFY(run.result().has_value());
        QTRY_COMPARE_WITH_TIMEOUT(SelectedOf("list"), id, TIMEOUT_MS);
    }

    // The answer of the backend is there: `loaded` comes only from it.
    void Open(const QString& id = ONE) {
        Select(id);
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_VERIFY_WITH_TIMEOUT(Panel()->property("loaded").toBool(),
                                 TIMEOUT_MS);
    }

    // Open, then the tab All files, which lists every file. Set as the panel
    // does not keep it: nothing is written to the store.
    void OpenAll(const QString& id = ONE) {
        Open(id);
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(Panel()->setProperty("tab", "all"));
    }

    QString Canonical(const QString& path) const {
        return QFileInfo(path).canonicalFilePath();
    }

    QQuickItem* Panel() { return PanelByInstance("artifacts"); }
    QQuickItem* In(const char* name) {
        return Panel() == nullptr ? nullptr
                                  : Panel()->findChild<QQuickItem*>(name);
    }

    // The values of a label of each row, in the order of the list.
    QStringList Rows(const QString& label) {
        QStringList texts;
        for (QQuickItem* item : ItemsNamed(label)) {
            // The list keeps the headers it has dropped, hidden, to reuse them.
            if (Panel()->isAncestorOf(item) && item->isVisible()) {
                texts.append(item->property("text").toString());
            }
        }
        return texts;
    }
    QStringList Names() { return Rows("artifactsName"); }

    // The picture of the viewer: the Repeater makes it, so it is no QObject
    // child of the panel.
    QQuickItem* TheImage() {
        const QList<QQuickItem*> images = ItemsNamed("artifactsImage");
        return images.isEmpty() ? nullptr : images.first();
    }

    QString Kind() { return Panel()->property("viewerKind").toString(); }

    // The tab chips as the panel shows them: "Results 1", "All files 3".
    QStringList Tabs() {
        QStringList texts;
        for (QQuickItem* item : ItemsNamed("artifactsTab")) {
            if (Panel()->isAncestorOf(item)) {
                texts.append(item->property("text").toString());
            }
        }
        return texts;
    }
    QStringList Groups() { return Rows("artifactsGroup"); }
    // The headers are made and dropped by the list as it scrolls and changes:
    // the list waits for the ones it shows now.
    void WaitGroups(const QStringList& groups) {
        QTRY_COMPARE_WITH_TIMEOUT(Groups(), groups, TIMEOUT_MS);
    }
    QString TabNow() { return Panel()->property("tab").toString(); }

    // A click on the tab with this name ("results" or "all").
    void ClickTab(const QString& name) {
        const QString label = name == "all" ? "All files " : "Results ";
        QQuickItem* tab = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT(
            [&] {
                for (QQuickItem* item : ItemsNamed("artifactsTab")) {
                    if (Panel()->isAncestorOf(item) &&
                        item->property("text").toString().startsWith(label) &&
                        item->width() > 0) {
                        tab = item;
                    }
                }
                return tab != nullptr;
            }(),
            TIMEOUT_MS);
        if (tab == nullptr) {  // the analyzer does not see QTRY's return
            return;
        }
        // Until the layouts are polished, at the next frame, what was just
        // shown lies at 0, 0, over the tabs, and takes the click.
        NextFrame();
        const QPointF center =
            tab->mapToScene(QPointF(tab->width() / 2, tab->height() / 2));
        QTest::mouseClick(Window(), Qt::LeftButton, Qt::NoModifier,
                          center.toPoint());
        QTRY_COMPARE_WITH_TIMEOUT(TabNow(), name, TIMEOUT_MS);
    }

    // The item that has the keyboard, by its object name.
    QString KeyboardIn() {
        QQuickItem* item = Window()->activeFocusItem();
        // The list gives the keyboard to its current row.
        return item == nullptr                        ? QString()
               : item->objectName() == "artifactsRow" ? QString("artifactsList")
                                                      : item->objectName();
    }

    // The filter has the text and the panel has settled on it.
    void Type(const QString& text, const QString& expected = {}) {
        QQuickItem* filter = In("artifactsFilter");
        QVERIFY(filter != nullptr);
        filter->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(filter->hasActiveFocus(), TIMEOUT_MS);
        for (const QChar letter : text) {
            QTest::keyClick(Window(), letter.toLatin1());
        }
        QTRY_COMPARE_WITH_TIMEOUT(Panel()->property("query").toString(),
                                  expected.isEmpty() ? text : expected,
                                  TIMEOUT_MS);
    }

    // Selects the row with this name, as a click does.
    void Choose(const QString& name) {
        const QVariantList files = Panel()->property("shownFiles").toList();
        int index = -1;
        for (int i = 0; i < files.size(); ++i) {
            if (files.at(i).toMap().value("name").toString() == name) {
                index = i;
            }
        }
        QVERIFY2(index >= 0, qPrintable(name));
        // The list makes the rows that are in view: bring this one there.
        QMetaObject::invokeMethod(In("artifactsList"), "positionViewAtIndex",
                                  Q_ARG(int, index), Q_ARG(int, 0));
        // A list that has just got another model (a change of the tab) moves
        // its rows and headers at the next frame.
        NextFrame();
        QQuickItem* row = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT(
            [&] {
                for (QQuickItem* item : ItemsNamed("artifactsRow")) {
                    if (item->property("index").toInt() == index &&
                        item->height() > 0) {
                        row = item;
                    }
                }
                return row != nullptr;
            }(),
            TIMEOUT_MS);
        if (row == nullptr) {  // the analyzer does not see QTRY's return
            return;
        }
        const QPointF center =
            row->mapToScene(QPointF(row->width() / 2, row->height() / 2));
        QTest::mouseClick(Window(), Qt::LeftButton, Qt::NoModifier,
                          center.toPoint());
        QTRY_COMPARE_WITH_TIMEOUT(
            Panel()->property("selected").value<QVariantMap>().value("name"),
            QVariant(name), TIMEOUT_MS);
    }

    bool Shown(const char* name) {
        QQuickItem* item = In(name);
        return item != nullptr && item->isVisible() && item->width() > 0 &&
               item->height() > 0;
    }

    // The frame after the change, in which the layout has settled.
    void NextFrame() {
        QSignalSpy swapped(Window(), SIGNAL(frameSwapped()));
        Window()->update();
        QVERIFY(swapped.wait(TIMEOUT_MS) || !swapped.isEmpty());
    }

    // The document of the Markdown viewer.
    QTextDocument* Document() {
        QQuickItem* item = In("artifactsMarkdown");
        auto* quick =
            item == nullptr
                ? nullptr
                : item->property("textDocument").value<QQuickTextDocument*>();
        return quick == nullptr ? nullptr : quick->textDocument();
    }

    // The format of the first fragment of the document with this text.
    QTextCharFormat FormatOf(const QString& text) {
        QTextDocument* document = Document();
        for (QTextBlock block = document == nullptr ? QTextBlock()
                                                    : document->begin();
             block.isValid(); block = block.next()) {
            for (auto it = block.begin(); !it.atEnd(); ++it) {
                if (it.fragment().text().contains(text)) {
                    return it.fragment().charFormat();
                }
            }
        }
        return {};
    }

    // The addresses of the pictures of the document.
    QStringList Pictures() {
        QStringList names;
        QTextDocument* document = Document();
        for (QTextBlock block = document == nullptr ? QTextBlock()
                                                    : document->begin();
             block.isValid(); block = block.next()) {
            for (auto it = block.begin(); !it.atEnd(); ++it) {
                if (it.fragment().charFormat().isImageFormat()) {
                    names.append(
                        it.fragment().charFormat().toImageFormat().name());
                }
            }
        }
        return names;
    }

    // The block of the document whose text has `text`.
    QTextBlock BlockOf(const QString& text) {
        QTextDocument* document = Document();
        for (QTextBlock block = document == nullptr ? QTextBlock()
                                                    : document->begin();
             block.isValid(); block = block.next()) {
            if (block.text().contains(text)) {
                return block;
            }
        }
        return {};
    }

    // The room between the lines of two blocks of the document.
    double Gap(const QString& above, const QString& below) {
        const QTextBlock first = BlockOf(above);
        const QTextBlock second = BlockOf(below);
        if (!first.isValid() || !second.isValid()) {
            return -1;
        }
        auto* layout = Document()->documentLayout();
        return layout->blockBoundingRect(second).top() -
               layout->blockBoundingRect(first).bottom();
    }

    // Where the text of the block starts, from the left of the document.
    double LeftOf(const QString& text) {
        const QTextBlock block = BlockOf(text);
        return block.isValid() && block.layout()->lineCount() > 0
                   ? block.layout()->lineAt(0).x() +
                         block.layout()->position().x()
                   : -1;
    }

    void SelectText(int from, int to) {
        QMetaObject::invokeMethod(In("artifactsMarkdown"), "select",
                                  Q_ARG(int, from), Q_ARG(int, to));
    }

    // A value as the QML of the panel sees it.
    QVariant InQml(const QString& expression) {
        QQmlExpression evaluated(qmlContext(Panel()), Panel(), expression);
        return evaluated.evaluate();
    }

    // The file `name` of the cwd with `content` is shown, rendered.
    void ShowMarkdown(const QByteArray& content) {
        QVERIFY(WriteFile(Work("doc.md"), content));
        // The picture that DOCUMENT names.
        QVERIFY(SavePicture(Work("chart.png"), 900, 300));
        Boot(Files(
            {Entry(Work("doc.md"), QDateTime::currentMSecsSinceEpoch())}));
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenAll();
        Choose("doc.md");
        QTRY_VERIFY_WITH_TIMEOUT(Shown("artifactsMarkdown"), TIMEOUT_MS);
    }

    // One file of each kind under the cwd, `age` seconds older than now each,
    // the newest first in the order given. Returns the entries.
    QJsonArray Fixture(const QStringList& names, bool planFirst = false) {
        QJsonArray entries;
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        int age = 0;
        for (const QString& name : names) {
            const QString path = Work(name);
            const QString extension = QFileInfo(name).suffix();
            bool wrote = false;
            if (extension == "png" || extension == "jpg") {
                wrote = SavePicture(path, 200, 120);
            } else if (extension == "svg") {
                wrote = WriteFile(path, SVG);
            } else if (extension == "gif") {
                wrote = WriteFile(path, TINY_GIF);
            } else if (extension == "md") {
                wrote = WriteFile(path, MARKDOWN);
            } else if (extension == "log" || extension == "txt") {
                wrote = WriteFile(path, LOG_TEXT);
            } else if (extension == "json") {
                wrote = WriteFile(path, "{\"jobs\": 3, \"ok\": true}\n");
            } else if (extension == "csv") {
                wrote = WriteFile(path, "name,count\nalpha,1\nbeta,2\n");
            } else {
                wrote = WriteFile(path, "<html></html>");
            }
            if (!wrote) {
                // A warning fails the case.
                qWarning() << "the fixture file could not be written:" << path;
                return {};
            }
            entries.append(Entry(path, now - 1000 * 60 * age,
                                 planFirst && entries.isEmpty()));
            ++age;
        }
        return entries;
    }

    // The tab kept for the panel, as the document of the store keeps it.
    QString SavedTab() {
        const QFuture<rpc::Result> read = Api_->Store().Get("artifacts");
        if (!QTest::qWaitFor([&] { return read.isFinished(); }, TIMEOUT_MS) ||
            !read.result()) {
            return {};
        }
        return read.result()
            ->toObject()
            .value("document")
            .toObject()
            .value("view")
            .toObject()
            .value("artifacts")
            .toObject()
            .value("tab")
            .toString();
    }

    // Three files in the cwd and one plan: b.md and the plan are results.
    QJsonArray TabsFixture() {
        QJsonArray list = Fixture({"a.png", "b.md", "c.log"});
        const QString plan = Dir_->filePath("home/.claude/plans/plan-t.md");
        if (!WriteFile(plan, MARKDOWN)) {
            qWarning() << "the fixture file could not be written:" << plan;
            return {};
        }
        list.replace(1, Result(list.at(1).toObject()));
        list.append(
            Entry(plan, QDateTime::currentMSecsSinceEpoch() - 5000, true));
        return list;
    }

    // Files for the filter: names in two folders, in order of age.
    QJsonArray FilterFixture() {
        QJsonArray list;
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        qint64 age = 0;
        for (const QString& name : {"Notes.MD", "plan-a.md", "plan-b.txt",
                                    "report.csv", "sub/Notes2.md"}) {
            if (!WriteFile(Work(name), name.endsWith(".csv")
                                           ? QByteArray("a,b\n1,2\n")
                                           : MARKDOWN)) {
                qWarning() << "the fixture file could not be written:" << name;
                return {};
            }
            list.append(Entry(Work(name), now - 1000 * age++));
        }
        return list;
    }

    // The panel is as wide as `width`: the window around the slot of the list.
    void ResizePanel(int width, int height = 720) {
        Window()->resize(int(SlotByInstance("list")->width()) + 1 + width,
                         height);
        QTRY_COMPARE_WITH_TIMEOUT(Panel()->width(), double(width), TIMEOUT_MS);
        NextFrame();
    }

    // Where the item lies in the panel.
    QRectF InPanel(const char* name) {
        QQuickItem* item = In(name);
        return item == nullptr
                   ? QRectF()
                   : item->mapRectToItem(
                         Panel(), QRectF(0, 0, item->width(), item->height()));
    }

    // The list and the filter over it.
    QRectF ListColumn() {
        QQuickItem* column = In("artifactsList")->parentItem()->parentItem();
        return column->mapRectToItem(
            Panel(), QRectF(0, 0, column->width(), column->height()));
    }

    // The chosen row lies whole in the list.
    bool ChoiceInView() {
        QQuickItem* const list = In("artifactsList");
        for (QQuickItem* row : ItemsNamed("artifactsRow")) {
            if (row->property("current").toBool()) {
                const QRectF at = row->mapRectToItem(
                    list, QRectF(0, 0, row->width(), row->height()));
                return at.top() >= 0 && at.bottom() <= list->height();
            }
        }
        return false;
    }

    // Results and All files of a few folders at a large font, on Results.
    void BootNotesAtALargeFont() {
        QVERIFY(
            WriteFile(Dir_->filePath("config/settings.json"),
                      QJsonDocument(QJsonObject{{"uiFontSize", 26}}).toJson()));
        WorkName_ = "notes";
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        QJsonArray list;
        int age = 0;
        const QString plan = Dir_->filePath("home/.claude/plans/plan.md");
        QVERIFY(WriteFile(plan, "x\n"));
        list.append(Result(Entry(plan, now, true)));
        for (const QString& name :
             {"docs/report.md", "shots/a.png", "shots/b.png", "docs/setup.md",
              "build/run.log", "tmp/notes.txt"}) {
            QVERIFY(WriteFile(Work(name), "x\n"));
            const QJsonObject entry = Entry(Work(name), now - 1000 * ++age);
            list.append(age < 4 ? Result(entry) : entry);
        }
        Boot(Files(list));
        if (QTest::currentTestFailed()) {
            return;
        }
        Window()->resize(qMax(1040, Window()->minimumWidth()),
                         qMax(720, Window()->minimumHeight()));
        Open();
        QTRY_COMPARE_WITH_TIMEOUT(Names().size(), 4, TIMEOUT_MS);
    }

    // The value of the property of the list, a real.
    double ListReal(const char* name) {
        return In("artifactsList")->property(name).toDouble();
    }

    // Sets the query of the filter as the field would, and waits for the list.
    void Query(const QString& query) {
        Panel()->setProperty("query", query);
        QTRY_COMPARE_WITH_TIMEOUT(Panel()->property("query").toString(), query,
                                  TIMEOUT_MS);
    }

private slots:
    void init() {
        WorkName_ = "work";
        Prepare();
        QVERIFY(QDir().mkpath(Work()));
        QVERIFY(QDir().mkpath(Dir_->filePath("home")));
        Home_.emplace("HOME", Dir_->filePath("home").toUtf8());
        Socket_.emplace("ROOST_SOCKET", SocketPath().toUtf8());
        Config_.emplace("ROOST_CONFIG", Dir_->filePath("config").toUtf8());
    }
    void cleanup() {
        if (HasWindow() && Window() != nullptr) {
            (void)QTest::qWaitFor(
                [&] {
                    return Window()
                               ->incubationController()
                               ->incubatingObjectCount() == 0;
                },
                TIMEOUT_MS);
        }
        Teardown();
        Config_.reset();
        Socket_.reset();
        Home_.reset();
    }

    // A file of the job folder of the session lies in ~/.claude/jobs/<id>: its
    // folder is the header `job`, `job/tmp` for a subfolder, not that path.
    void AJobFileIsUnderTheShortJobFolder() {
        const QString plan = Dir_->filePath("home/.claude/jobs/job-id/plan.md");
        const QString scratch =
            Dir_->filePath("home/.claude/jobs/job-id/tmp/scratch.md");
        QVERIFY(WriteFile(plan, MARKDOWN));
        QVERIFY(WriteFile(scratch, MARKDOWN));
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        Boot(Files({Entry(plan, now, false, "plan.md"),
                    Entry(scratch, now - 1000, false, "tmp/scratch.md")}));
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenAll();
        QTRY_COMPARE_WITH_TIMEOUT(
            Tabs(), (QStringList{"Results 0", "All files 2"}), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Groups(), (QStringList{"job", "job/tmp"}),
                                  TIMEOUT_MS);
        QCOMPARE(Names(), (QStringList{"plan.md", "scratch.md"}));
        // The row is the name and the time: the folder is in the header.
        QCOMPARE(Rows("artifactsTime").size(), 2);
        QVERIFY(Rows("artifactsDetail").isEmpty());
        QVERIFY(SaveSnapshot(Window(), "job"));
    }

    // All files groups by folder under the cwd, the cwd itself under its own
    // name, the groups by their newest file, the files of a group newest
    // first; a plan is under `plans`. Results has no groups, and calls a plan
    // "Plan" with its file name under it.
    void TheListIsGroupedByFolderNewestFirst() {
        const QJsonArray entries = Fixture({"old.png", "notes.md", "run.log"});
        QVERIFY(WriteFile(Work("sub/dir/report.txt"), LOG_TEXT));
        QJsonArray list = entries;
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        list.prepend(Entry(Work("sub/dir/report.txt"), now + 500));
        // A plan lies in the config of the agent, outside the cwd.
        const QString plan = Dir_->filePath("home/.claude/plans/plan-1.md");
        QVERIFY(WriteFile(plan, MARKDOWN));
        list.append(Entry(plan, now + 1000, true));
        Boot(Files(list));
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenAll();
        QTRY_COMPARE_WITH_TIMEOUT(
            Tabs(), (QStringList{"Results 1", "All files 5"}), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(
            Names(),
            (QStringList{"plan-1.md", "report.txt", "old.png", "notes.md",
                         "run.log"}),
            TIMEOUT_MS);
        // The cwd is `work`; the plan is the newest, then `sub/dir`.
        WaitGroups({"plans", "sub/dir", "work"});
        // A row of All files is the name and the time.
        QVERIFY(Rows("artifactsDetail").isEmpty());
        ClickTab("results");
        QTRY_COMPARE_WITH_TIMEOUT(Names(), (QStringList{"Plan"}), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Rows("artifactsDetail"),
                                  (QStringList{"plan-1.md"}), TIMEOUT_MS);
        WaitGroups({});
        // The plan is Markdown: rendered.
        QTRY_COMPARE_WITH_TIMEOUT(Kind(), QString("markdown"), TIMEOUT_MS);
        // The session was opened with its id.
        const QList<QJsonObject> opens = Calls("open");
        QVERIFY(!opens.isEmpty());
        QCOMPARE(opens.last().value("args").toObject().value("session"),
                 QJsonValue(ONE));
    }

    // The viewer follows the extension: images with the image view, Markdown
    // rendered, text kinds in monospace, html and pdf without a view.
    void TheViewerFollowsTheExtension() {
        const QStringList names{"a.png", "b.jpg",  "c.gif", "d.svg",
                                "e.md",  "f.txt",  "g.log", "h.json",
                                "i.csv", "j.html", "k.pdf"};
        Boot(Files(Fixture(names)));
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenAll();
        QTRY_COMPARE_WITH_TIMEOUT(Names().size(), names.size(), TIMEOUT_MS);
        const QMap<QString, QString> kinds{
            {"a.png", "image"},     {"b.jpg", "image"},   {"c.gif", "image"},
            {"d.svg", "image"},     {"e.md", "markdown"}, {"f.txt", "text"},
            {"g.log", "text"},      {"h.json", "text"},   {"i.csv", "text"},
            {"j.html", "external"}, {"k.pdf", "external"}};
        const QMap<QString, const char*> views{
            {"image", "artifactsImageView"},
            {"markdown", "artifactsMarkdownView"},
            {"text", "artifactsTextView"},
            {"external", "artifactsExternal"}};
        for (const QString& name : names) {
            Choose(name);
            const QString kind = kinds.value(name);
            QTRY_COMPARE_WITH_TIMEOUT(Kind(), kind, TIMEOUT_MS);
            // Only the view of its kind is on screen.
            for (auto view = views.begin(); view != views.end(); ++view) {
                QTRY_COMPARE_WITH_TIMEOUT(In(view.value())->isVisible(),
                                          view.key() == kind, TIMEOUT_MS);
            }
            if (kind == "image") {
                // The picture is read: it has a size.
                QTRY_VERIFY_WITH_TIMEOUT(
                    TheImage() != nullptr && TheImage()->implicitWidth() > 0,
                    TIMEOUT_MS);
            }
        }
        // The text kinds hold the text of the file, in the monospace font.
        Choose("g.log");
        QTRY_COMPARE_WITH_TIMEOUT(
            In("artifactsText")->property("text").toString(),
            QString::fromUtf8(LOG_TEXT), TIMEOUT_MS);
        QVERIFY(In("artifactsText")->property("readOnly").toBool());
        // QFont::fixedPitch is only the request; the advances tell the face.
        const QFontMetricsF face(
            In("artifactsText")->property("font").value<QFont>());
        QCOMPARE(face.horizontalAdvance(u'i'), face.horizontalAdvance(u'W'));
        // Markdown is rendered as Markdown.
        Choose("e.md");
        QTRY_VERIFY_WITH_TIMEOUT(
            Document() != nullptr &&
                Document()->firstBlock().text() == "Release notes",
            TIMEOUT_MS);
        // A file with no view offers the default app.
        Choose("k.pdf");
        QTRY_VERIFY_WITH_TIMEOUT(Shown("artifactsOpen"), TIMEOUT_MS);
        QVERIFY(!In("artifactsFit")->isVisible());
    }

    // A drag of the divider lays the Markdown out again at every step. With a
    // text of more than 64 nodes (a table) Qt 6.12.0 lost the place of the
    // reused glyph nodes from the third layout on, and the render thread
    // crashed in QSGBatchRenderer (QTBUG-151670, fixed in Qt 6.12.1). The
    // software renderer, which offscreen uses by default, has no batches and
    // never reaches the bug: the case is run with the RHI renderer by
    // artifacts_panel_test_rhi (tests/CMakeLists.txt).
    void AMarkdownTableSurvivesADragOfTheDivider() {
        if (qVersion() == QLatin1String("6.12.0") &&
            qEnvironmentVariable("QT_QUICK_BACKEND") == QLatin1String("rhi")) {
            QSKIP("QTBUG-151670: Qt 6.12.0 crashes here, fixed in 6.12.1");
        }
        QVERIFY(WriteFile(Work("plan.md"), MARKDOWN_TABLE));
        Boot(Files(
            {Entry(Work("plan.md"), QDateTime::currentMSecsSinceEpoch())}));
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenAll();
        Choose("plan.md");
        QTRY_COMPARE_WITH_TIMEOUT(Kind(), QString("markdown"), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Shown("artifactsMarkdown"), TIMEOUT_MS);
        // Narrower than `readableColumns` at any font: a wider text keeps its
        // width while the panel changes.
        ResizePanel(500);
        QQuickItem* const slot = SlotByInstance("list");
        const QPoint from =
            slot->mapToScene(QPointF(slot->width(), 60)).toPoint();
        QSet<int> widths;
        QTest::mousePress(Window(), Qt::LeftButton, Qt::NoModifier, from);
        for (int step = 1; step <= 12; ++step) {
            QTest::mouseMove(Window(),
                             from + QPoint(step % 2 == 0 ? 0 : 40, 0));
            NextFrame();
            widths.insert(qRound(In("artifactsMarkdown")->width()));
        }
        QTest::mouseRelease(Window(), Qt::LeftButton, Qt::NoModifier, from);
        // The drag did reach the viewer: its text was laid out at two widths.
        QCOMPARE(widths.size(), 2);
    }

    // The header of the layout (PanelHeader.qml) is over the panel and has the
    // close: the buttons of the viewer's head lie under it.
    void TheViewerHeadIsUnderTheHeaderOfTheLayout() {
        Boot(Files(Fixture({"page.html"})));
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenAll();
        QTRY_VERIFY_WITH_TIMEOUT(
            Shown("artifactsOpen") && Shown("artifactsReveal"), TIMEOUT_MS);
        QQuickItem* const slot = SlotByInstance("artifacts");
        QQuickItem* const header = slot->findChild<QQuickItem*>("panelHeader");
        QVERIFY(header != nullptr && header->isVisible());
        const auto rect = [](QQuickItem* item) {
            return item->mapRectToScene(
                QRectF(0, 0, item->width(), item->height()));
        };
        for (const char* name : {"artifactsOpen", "artifactsReveal"}) {
            QQuickItem* const control = In(name);
            QVERIFY2(control != nullptr, name);
            QVERIFY2(!rect(header).intersects(rect(control)), name);
        }
    }

    // Open and Show in folder: the button and the command, the file and its
    // folder go to the system.
    void OpenAndRevealGoToTheSystem() {
        Boot(Files(Fixture({"page.html", "other.pdf"})));
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenAll();
        QTRY_COMPARE_WITH_TIMEOUT(Names().size(), 2, TIMEOUT_MS);
        UrlSink sink;
        const QString first = QFileInfo(Work("page.html")).canonicalFilePath();
        const QString folder = QFileInfo(Work()).canonicalFilePath();
        QTRY_VERIFY_WITH_TIMEOUT(Shown("artifactsOpen"), TIMEOUT_MS);
        const auto click = [&](const char* name) {
            // The head lays its buttons out at the next frame.
            NextFrame();
            QQuickItem* item = In(name);
            const QPointF center = item->mapToScene(
                QPointF(item->width() / 2, item->height() / 2));
            QTest::mouseClick(Window(), Qt::LeftButton, Qt::NoModifier,
                              center.toPoint());
        };
        click("artifactsOpen");
        QTRY_COMPARE_WITH_TIMEOUT(sink.Urls.size(), 1, TIMEOUT_MS);
        QCOMPARE(QFileInfo(sink.Urls.at(0)).canonicalFilePath(), first);
        click("artifactsReveal");
        QTRY_COMPARE_WITH_TIMEOUT(sink.Urls.size(), 2, TIMEOUT_MS);
        QCOMPARE(QFileInfo(sink.Urls.at(1)).canonicalFilePath(), folder);
        // The commands of the plugin do the same, whatever has the keyboard:
        // a button that has it does not change what a command does.
        In("artifactsReveal")->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(In("artifactsReveal")->hasActiveFocus(),
                                 TIMEOUT_MS);
        for (const char* command :
             {"artifacts.openExternal", "artifacts.reveal"}) {
            const QFuture<rpc::Result> run =
                Api_->Commands().Run(command, QJsonValue());
            QTRY_VERIFY_WITH_TIMEOUT(run.isFinished(), TIMEOUT_MS);
            QVERIFY(run.result().has_value());
        }
        QTRY_COMPARE_WITH_TIMEOUT(sink.Urls.size(), 4, TIMEOUT_MS);
        QCOMPARE(QFileInfo(sink.Urls.at(2)).canonicalFilePath(), first);
        QCOMPARE(QFileInfo(sink.Urls.at(3)).canonicalFilePath(), folder);
    }

    // A relative link of a markdown file lies beside the file; one with a
    // scheme goes as it is.
    void ARelativeLinkOfAMarkdownFileLiesBesideIt() {
        Boot(Files(Fixture({"summary.md"})));
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenAll();
        QTRY_COMPARE_WITH_TIMEOUT(Names().size(), 1, TIMEOUT_MS);
        const auto resolve = [&](const QString& link) {
            QVariant url;
            QMetaObject::invokeMethod(Panel(), "linkUrl",
                                      Q_RETURN_ARG(QVariant, url),
                                      Q_ARG(QVariant, link));
            return url.toString();
        };
        QVERIFY(WriteFile(Work("notes/a.md"), "a\n"));
        QCOMPARE(
            resolve("notes/a.md"),
            QUrl::fromLocalFile(Canonical(Work()) + "/notes/a.md").toString());
        QCOMPARE(resolve("https://example.com/x"),
                 QString("https://example.com/x"));
    }

    // Enter opens the file, but a button that has the keyboard is pressed by
    // it, as a button is.
    void EnterPressesTheButtonThatHasTheKeyboard() {
        Boot(Files(Fixture({"page.html"})));
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenAll();
        QTRY_COMPARE_WITH_TIMEOUT(Names().size(), 1, TIMEOUT_MS);
        UrlSink sink;
        QTRY_VERIFY_WITH_TIMEOUT(Shown("artifactsReveal"), TIMEOUT_MS);
        In("artifactsReveal")->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(In("artifactsReveal")->hasActiveFocus(),
                                 TIMEOUT_MS);
        QTest::keyClick(Window(), Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(sink.Urls.size(), 1, TIMEOUT_MS);
        QCOMPARE(QFileInfo(sink.Urls.at(0)).canonicalFilePath(),
                 QFileInfo(Work()).canonicalFilePath());
        // In the list Enter opens the file.
        In("artifactsList")->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(In("artifactsList")->hasActiveFocus(),
                                 TIMEOUT_MS);
        QTest::keyClick(Window(), Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(sink.Urls.size(), 2, TIMEOUT_MS);
        QCOMPARE(QFileInfo(sink.Urls.at(1)).canonicalFilePath(),
                 QFileInfo(Work("page.html")).canonicalFilePath());
    }

    // Fit scales a large picture down and leaves a small one as it is; the
    // keys 1, = , - and 0 and the wheel zoom (through the keymap, `when:
    // artifacts.view`).
    void ZoomFitAndTheKeysOfTheImage() {
        QVERIFY(SavePicture(Work("big.png"), 3000, 2000));
        QVERIFY(SavePicture(Work("small.png"), 40, 30));
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        Boot(Files({Entry(Work("big.png"), now),
                    Entry(Work("small.png"), now - 1000)}));
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenAll();
        QTRY_COMPARE_WITH_TIMEOUT(Names().size(), 2, TIMEOUT_MS);
        const auto scale = [&] {
            return Panel()->property("imageScale").toDouble();
        };
        QTRY_VERIFY_WITH_TIMEOUT(
            TheImage() != nullptr && TheImage()->implicitWidth() == 3000,
            TIMEOUT_MS);
        // Fit: the whole picture is in the view.
        QTRY_VERIFY_WITH_TIMEOUT(scale() < 1.0, TIMEOUT_MS);
        QQuickItem* view = In("artifactsImageView");
        QVERIFY(TheImage()->width() <= view->width() + 1);
        QVERIFY(TheImage()->height() <= view->height() + 1);
        const double fitted = scale();

        // The keys reach the panel when the keyboard is in it.
        In("artifactsList")->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(In("artifactsList")->hasActiveFocus(),
                                 TIMEOUT_MS);
        QTest::keyClick(Window(), Qt::Key_1);
        QTRY_COMPARE_WITH_TIMEOUT(scale(), 1.0, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(TheImage()->width() == 3000, TIMEOUT_MS);
        QTest::keyClick(Window(), Qt::Key_Minus);
        QTRY_COMPARE_WITH_TIMEOUT(scale(), 0.8, TIMEOUT_MS);
        QTest::keyClick(Window(), Qt::Key_Equal);
        QTest::keyClick(Window(), Qt::Key_Equal);
        QTRY_COMPARE_WITH_TIMEOUT(scale(), 1.25, TIMEOUT_MS);
        QTest::keyClick(Window(), Qt::Key_0);
        QTRY_COMPARE_WITH_TIMEOUT(scale(), fitted, TIMEOUT_MS);

        // The wheel zooms in: a step up grows the scale.
        const QPoint at =
            view->mapToScene(QPointF(view->width() / 2, view->height() / 2))
                .toPoint();
        QWheelEvent wheel(at, Window()->mapToGlobal(at), QPoint(),
                          QPoint(0, 120), Qt::NoButton, Qt::NoModifier,
                          Qt::NoScrollPhase, false);
        QCoreApplication::sendEvent(Window(), &wheel);
        QTRY_VERIFY_WITH_TIMEOUT(scale() > fitted, TIMEOUT_MS);

        // A small picture is not scaled up by Fit.
        Choose("small.png");
        QTRY_COMPARE_WITH_TIMEOUT(scale(), 1.0, TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(TheImage()->width(), 40.0, TIMEOUT_MS);
    }

    // The session has no files: the panel says so, and the list is not there.
    void ASessionWithoutFilesSaysSo() {
        Boot(Files({}));
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QTRY_VERIFY_WITH_TIMEOUT(Shown("artifactsEmpty"), TIMEOUT_MS);
        QCOMPARE(In("artifactsEmptyTitle")->property("text").toString(),
                 QString("No files yet"));
        QVERIFY(In("artifactsEmptyHint")->isVisible());
        QVERIFY(!In("artifactsContent")->isVisible());
        QVERIFY(Names().isEmpty());
        NextFrame();
        QVERIFY(SaveSnapshot(Window(), "empty"));
    }

    // A changed event replaces the list: new files come in, the one that
    // vanished goes, and the choice moves to a file that is still there.
    void TheListFollowsTheChangedEvent() {
        const QJsonArray three = Fixture({"c.png", "b.md", "a.log"});
        Boot(Files(QJsonArray{three.at(0), three.at(1)}));
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenAll();
        QTRY_COMPARE_WITH_TIMEOUT(Names(), (QStringList{"c.png", "b.md"}),
                                  TIMEOUT_MS);
        // Empty first.
        QTRY_COMPARE_WITH_TIMEOUT(Kind(), QString("image"), TIMEOUT_MS);
        // A new file, the newest.
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        QVERIFY(WriteFile(Work("new.json"), "{}\n"));
        QJsonArray more = three;
        more.prepend(Entry(Work("new.json"), now + 5000));
        Publish(Files(more));
        QTRY_COMPARE_WITH_TIMEOUT(
            Names(), (QStringList{"new.json", "c.png", "b.md", "a.log"}),
            TIMEOUT_MS);
        // The choice stays on its file while it is there.
        QCOMPARE(Panel()->property("selectedPath").toString(),
                 Canonical(Work("c.png")));
        // The chosen file is gone: the choice goes to the first.
        Publish(Files(QJsonArray{more.at(0), more.at(2)}));
        QTRY_COMPARE_WITH_TIMEOUT(Names(), (QStringList{"new.json", "b.md"}),
                                  TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Panel()->property("selectedPath").toString(),
                                  Canonical(Work("new.json")), TIMEOUT_MS);
        // Every file is gone: the empty state.
        Publish(Files({}));
        QTRY_VERIFY_WITH_TIMEOUT(Shown("artifactsEmpty"), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Names().isEmpty(), TIMEOUT_MS);
        // The event of a file changed in place re-reads the text.
        QVERIFY(WriteFile(Work("notes.txt"), "first\n"));
        Publish(Files({Entry(Work("notes.txt"), now + 6000)}));
        QTRY_COMPARE_WITH_TIMEOUT(
            In("artifactsText")->property("text").toString(),
            QString("first\n"), TIMEOUT_MS);
        QVERIFY(WriteFile(Work("notes.txt"), "second, longer\n"));
        Publish(Files({Entry(Work("notes.txt"), now + 7000)}));
        QTRY_COMPARE_WITH_TIMEOUT(
            In("artifactsText")->property("text").toString(),
            QString("second, longer\n"), TIMEOUT_MS);
    }

    // The session of the panel changes: the list of the first is closed, the
    // list of the second is opened.
    void ASessionThatChangesIsClosedAndTheNextOpened() {
        Boot(Files({}));
        if (QTest::currentTestFailed()) {
            return;
        }
        Open(ONE);
        QTRY_COMPARE_WITH_TIMEOUT(Calls("open").size(), 1, TIMEOUT_MS);
        Open(TWO);
        QTRY_COMPARE_WITH_TIMEOUT(Calls("open").size(), 2, TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Calls("close").size(), 1, TIMEOUT_MS);
        QCOMPARE(Calls("close").at(0).value("args").toObject().value("session"),
                 QJsonValue(ONE));
        QCOMPARE(Calls("open").at(1).value("args").toObject().value("session"),
                 QJsonValue(TWO));
    }

    // The cwd comes (or changes) after the list: the groups are made again
    // from the list as it was sent, a plan stays a plan and a result.
    void ThePlacesSurviveARefreshOfTheCwd() {
        const QString plan = Dir_->filePath("home/.claude/plans/plan-2.md");
        QVERIFY(WriteFile(plan, MARKDOWN));
        QVERIFY(WriteFile(Work("sub/note.txt"), LOG_TEXT));
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        Boot(Files(
            {Entry(plan, now, true), Entry(Work("sub/note.txt"), now - 1)}));
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenAll();
        QTRY_COMPARE_WITH_TIMEOUT(
            Tabs(), (QStringList{"Results 1", "All files 2"}), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Groups(), (QStringList{"plans", "sub"}),
                                  TIMEOUT_MS);
        // Another cwd, then the real one again: refreshCwd shows the list anew.
        Panel()->setProperty("cwd", "/elsewhere");
        QMetaObject::invokeMethod(Panel(), "refreshCwd");
        QTRY_COMPARE_WITH_TIMEOUT(Groups(), (QStringList{"plans", "sub"}),
                                  TIMEOUT_MS);
        QCOMPARE(Tabs(), (QStringList{"Results 1", "All files 2"}));
        for (const QVariant& file : Panel()->property("files").toList()) {
            const QVariantMap entry = file.toMap();
            QCOMPARE(entry.value("plan").toBool(),
                     entry.value("name").toString() == "plan-2.md");
            QCOMPARE(entry.value("result").toBool(),
                     entry.value("plan").toBool());
        }
    }

    // The panel goes: its list is closed.
    void TheListIsClosedWhenThePanelIsUnloaded() {
        Boot(Files({}));
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QCOMPARE(Calls("close").size(), 0);
        LayoutNode list;
        list.Instance = "list";
        list.Panel = LIST;
        Layout layout;
        layout.Root = std::move(list);
        Shell_->SetLayout(layout);
        QTRY_VERIFY_WITH_TIMEOUT(Panel() == nullptr, TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Calls("close").size(), 1, TIMEOUT_MS);
        QCOMPARE(Calls("close").at(0).value("args").toObject().value("session"),
                 QJsonValue(ONE));
    }

    // The cwd comes before the answer of open: an empty list that is not an
    // answer says nothing, so no "No files yet" until the answer is there.
    void NoEmptyTextBeforeTheAnswerOfOpen() {
        const QString gate = Dir_->filePath("release-open");
        Boot(Files({}), false, gate);
        if (QTest::currentTestFailed()) {
            return;
        }
        Select(ONE);
        if (QTest::currentTestFailed()) {
            return;
        }
        // The session is opened (the answer is held) and its cwd is known:
        // the list was applied once more without an answer.
        QTRY_VERIFY2_WITH_TIMEOUT(
            !Panel()->property("openedRef").isNull() &&
                !Panel()->property("cwd").toString().isEmpty(),
            qPrintable(Panel()->property("openedRef").toString() + "|" +
                       Panel()->property("cwd").toString()),
            TIMEOUT_MS);
        QVERIFY(!Panel()->property("loaded").toBool());
        QVERIFY(!In("artifactsEmpty")->isVisible());
        QFile release(gate);
        QVERIFY(release.open(QIODevice::WriteOnly));
        release.close();
        QTRY_VERIFY_WITH_TIMEOUT(Panel()->property("loaded").toBool(),
                                 TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(In("artifactsEmpty")->isVisible(), TIMEOUT_MS);
        QCOMPARE(In("artifactsEmptyTitle")->property("text").toString(),
                 QString("No files yet"));
    }

    // An event of the session that was shown is not applied to the next one.
    void AnEventOfTheOldSessionIsIgnored() {
        Boot(Files({}));
        if (QTest::currentTestFailed()) {
            return;
        }
        Open(ONE);
        OpenAll(TWO);
        QTRY_COMPARE_WITH_TIMEOUT(Calls("close").size(), 1, TIMEOUT_MS);
        QVERIFY(WriteFile(Work("old.txt"), "old\n"));
        QVERIFY(WriteFile(Work("new.txt"), "new\n"));
        // Every list the panel ever had, not the last one: a list that was
        // there for a moment is a failure too.
        Seen_.clear();
        QVERIFY(connect(Panel(), SIGNAL(filesChanged()), this,
                        SLOT(RememberFiles())));
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        Publish(Files({Entry(Work("old.txt"), now)}));
        // The event of the shown session comes after, on the same queue: when
        // it is applied, the earlier one has been delivered.
        QVERIFY(PublishFromBackend(*Api_, EVENT_TWO,
                                   Files({Entry(Work("new.txt"), now)})));
        QTRY_COMPARE_WITH_TIMEOUT(Names(), QStringList{"new.txt"}, TIMEOUT_MS);
        QVERIFY(Seen_.contains("new.txt"));
        QVERIFY(!Seen_.contains("old.txt"));
    }

    // The panel is a companion of the terminal, not the terminal: Enter in the
    // list gives the keyboard to the terminal, whatever order the panels have.
    void OpeningASessionGivesTheKeyboardToTheTerminalNotTheArtifacts() {
        Boot(Files({}), true);
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_VERIFY_WITH_TIMEOUT(PanelByInstance("terminal") != nullptr,
                                 TIMEOUT_MS);
        Open();
        QTRY_VERIFY_WITH_TIMEOUT(SlotByInstance("terminal")->hasActiveFocus(),
                                 TIMEOUT_MS);
        QVERIFY(!SlotByInstance("artifacts")->hasActiveFocus());
    }

    // The tabs count their files and each keeps its chosen file.
    void TheTabsCountTheirFilesAndKeepTheirChoice() {
        Boot(Files(TabsFixture()));
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QTRY_COMPARE_WITH_TIMEOUT(
            Tabs(), (QStringList{"Results 2", "All files 4"}), TIMEOUT_MS);
        QCOMPARE(TabNow(), QString("results"));
        const auto chosen = [&] {
            return Panel()
                ->property("selected")
                .value<QVariantMap>()
                .value("name")
                .toString();
        };
        Choose("plan-t.md");
        ClickTab("all");
        Choose("c.log");
        ClickTab("results");
        QTRY_COMPARE_WITH_TIMEOUT(chosen(), QString("plan-t.md"), TIMEOUT_MS);
        ClickTab("all");
        QTRY_COMPARE_WITH_TIMEOUT(chosen(), QString("c.log"), TIMEOUT_MS);
        // A click on a tab does not take the keyboard from the list.
        QVERIFY(KeyboardIn() != "artifactsTab");
    }

    // A file out of the cwd says its folder, under its name in Results (no
    // groups there) and as the header in All files; it is read as any other,
    // and so is a picture beside it.
    void AFileOutOfTheCwdSaysWhereItIs() {
        const QString folder = Dir_->filePath("home/work/ops-notes");
        const QString report = folder + "/report.md";
        QVERIFY(QDir().mkpath(folder));
        QVERIFY(SavePicture(Dir_->filePath("home/work/ops-notes/chart.png"), 48,
                            30));
        QVERIFY(WriteFile(report, "# Outside\n\n![run](chart.png)\n"));
        const QJsonArray inside = Fixture({"b.md"});
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        Boot(Files(
            {Result(Entry(report, now)), Result(inside.at(0).toObject())}));
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QTRY_COMPARE_WITH_TIMEOUT(Names(), (QStringList{"report.md", "b.md"}),
                                  TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Rows("artifactsDetail"),
                                  (QStringList{"in ~/work/ops-notes"}),
                                  TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(In("artifactsMarkdown")
                                     ->property("text")
                                     .toString()
                                     .contains("chart.png"),
                                 TIMEOUT_MS);
        ClickTab("all");
        WaitGroups({"in ~/work/ops-notes", "work"});
        QTRY_VERIFY_WITH_TIMEOUT(Rows("artifactsDetail").isEmpty(), TIMEOUT_MS);
    }

    void PicturesOfAFileOutOfTheCwd_data() {
        QTest::addColumn<QString>("look");
        QTest::newRow("light") << QString("light");
        QTest::newRow("dark") << QString("dark");
    }
    void PicturesOfAFileOutOfTheCwd() {
        QFETCH(QString, look);
        std::optional<ScopedEnv> themeFile;
        if (look == "dark") {
            QVERIFY(WriteFile(Dir_->filePath("dark-theme.json"), DARK_THEME));
            QVERIFY(WriteFile(Dir_->filePath("config/settings.json"),
                              R"({"theme":"test"})"));
            themeFile.emplace("ROOST_TEST_THEME_FILE",
                              Dir_->filePath("dark-theme.json").toUtf8());
        }
        const QString folder = Dir_->filePath("home/work/ops-notes");
        const QString chart = folder + "/chart.png";
        QVERIFY(QDir().mkpath(folder));
        QVERIFY(SavePicture(Dir_->filePath("home/work/ops-notes/chart.png"),
                            480, 300));
        const QString report = folder + "/incident-report.md";
        QVERIFY(WriteFile(report, "# Outside\n\n![run](chart.png)\n"));
        const QString deep = Dir_->filePath(
            "home/work/ops-notes/2026/december/nightly-backup/summary.md");
        QVERIFY(WriteFile(deep, MARKDOWN));
        QVERIFY(WriteFile(Work("b.md"), MARKDOWN));
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        Boot(
            Files({Result(Entry(report, now)), Result(Entry(chart, now - 1000)),
                   Result(Entry(deep, now - 2000)),
                   Result(Entry(Work("b.md"), now - 3000))}));
        if (QTest::currentTestFailed()) {
            return;
        }
        Window()->resize(1040, 720);
        Open();
        QTRY_COMPARE_WITH_TIMEOUT(Names().size(), 4, TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Rows("artifactsDetail").size(), 3,
                                  TIMEOUT_MS);
        const auto shot = [&](const QString& step) {
            QTRY_VERIFY_WITH_TIMEOUT(
                [&] {
                    for (QQuickItem* icon : ItemsNamed("artifactsIcon")) {
                        if (icon->isVisible() &&
                            icon->property("status").toInt() != 1) {
                            return false;
                        }
                    }
                    return true;
                }(),
                TIMEOUT_MS);
            NextFrame();
            NextFrame();
            QVERIFY(SaveSnapshot(Window(), "outside-" + look + "-" + step));
        };
        shot("1-results");
        ClickTab("all");
        WaitGroups({"in ~/work/ops-notes",
                    "in ~/work/ops-notes/2026/december/nightly-backup",
                    "work"});
        shot("2-all");
        Window()->resize(int(SlotByInstance("list")->width() + 1 +
                             Panel()->property("minimumWidth").toDouble()),
                         Window()->height());
        shot("3-all-least");
        ClickTab("results");
        shot("4-results-least");
    }

    // Results is the tab of a panel with nothing kept: the files the backend
    // marks, newest first, with no groups and no filter.
    void ResultsIsTheDefault() {
        const QJsonArray three = Fixture({"c.png", "b.md", "a.log"});
        Boot(Files({three.at(0), Result(three.at(1).toObject()),
                    Result(three.at(2).toObject())}));
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QTRY_COMPARE_WITH_TIMEOUT(
            Tabs(), (QStringList{"Results 2", "All files 3"}), TIMEOUT_MS);
        QCOMPARE(TabNow(), QString("results"));
        QTRY_COMPARE_WITH_TIMEOUT(Names(), (QStringList{"b.md", "a.log"}),
                                  TIMEOUT_MS);
        WaitGroups({});
        QVERIFY(!In("artifactsFilter")->isVisible());
        QVERIFY(!In("artifactsNoResults")->isVisible());
    }

    // No file is a result, as with an adapter that marks none: the panel says
    // so and its button leads to every file.
    void EmptyResultsLeadToAllFiles() {
        Boot(Files(Fixture({"c.png", "b.md", "a.log"})));
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QTRY_VERIFY_WITH_TIMEOUT(Shown("artifactsShowAll"), TIMEOUT_MS);
        QCOMPARE(In("artifactsNoResultsTitle")->property("text").toString(),
                 QString("No results yet."));
        QQuickItem* const button = In("artifactsShowAll");
        QCOMPARE(button->property("text").toString(),
                 QString("Show all 3 files"));
        QVERIFY(Names().isEmpty());
        QVERIFY(!In("artifactsViewer")->isVisible());
        // The keyboard of the panel is on the button, not on the hidden list.
        Panel()->forceActiveFocus();
        QTRY_COMPARE_WITH_TIMEOUT(KeyboardIn(), QString("artifactsShowAll"),
                                  TIMEOUT_MS);
        const QPointF center = button->mapToScene(
            QPointF(button->width() / 2, button->height() / 2));
        QTest::mouseClick(Window(), Qt::LeftButton, Qt::NoModifier,
                          center.toPoint());
        QTRY_COMPARE_WITH_TIMEOUT(TabNow(), QString("all"), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(
            Names(), (QStringList{"c.png", "b.md", "a.log"}), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(KeyboardIn(), QString("artifactsList"),
                                  TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(SavedTab(), QString("all"), TIMEOUT_MS);
    }

    // The click on the tab takes no keyboard, and the filter it hides does not
    // keep it: the list gets it, or the button of the empty Results.
    void TheKeyboardLeavesTheHiddenFilter_data() {
        QTest::addColumn<bool>("results");
        QTest::addColumn<QString>("target");
        QTest::newRow("list") << true << QString("artifactsList");
        QTest::newRow("button") << false << QString("artifactsShowAll");
    }
    void TheKeyboardLeavesTheHiddenFilter() {
        QFETCH(bool, results);
        QFETCH(QString, target);
        Boot(Files(results ? TabsFixture() : FilterFixture()));
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenAll();
        Type("md");
        ClickTab("results");
        QTRY_COMPARE_WITH_TIMEOUT(KeyboardIn(), target, TIMEOUT_MS);
        // A letter is not typed into the query that is not seen.
        QTest::keyClick(Window(), 'x');
        QCOMPARE(Panel()->property("query").toString(), QString("md"));
    }

    // A button of the viewer head has the keyboard and the results go.
    void TheKeyboardLeavesTheButtonOfAResultThatIsGone() {
        Boot(Files(TabsFixture()));
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QTRY_VERIFY_WITH_TIMEOUT(Shown("artifactsOpen"), TIMEOUT_MS);
        In("artifactsOpen")->forceActiveFocus();
        QTRY_COMPARE_WITH_TIMEOUT(KeyboardIn(), QString("artifactsOpen"),
                                  TIMEOUT_MS);
        Publish(Files(Fixture({"a.png", "c.log"})));
        QTRY_COMPARE_WITH_TIMEOUT(KeyboardIn(), QString("artifactsShowAll"),
                                  TIMEOUT_MS);
    }

    // The keyboard is in the list of sessions: the panel hides what it had and
    // takes nothing; when the keyboard comes back it is on what is seen.
    void TheKeyboardOfAnotherPanelIsNotTaken() {
        Boot(Files(TabsFixture()));
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenAll();
        Type("md");
        QQuickItem* const list = PanelByInstance("list");
        if (list == nullptr) {  // for the analyzer
            return;
        }
        list->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(list->hasActiveFocus(), TIMEOUT_MS);
        QQuickItem* const there = Window()->activeFocusItem();
        QVERIFY(Panel()->setProperty("tab", "results"));
        Publish(Files(Fixture({"a.png", "c.log"})));
        QTRY_VERIFY_WITH_TIMEOUT(Shown("artifactsShowAll"), TIMEOUT_MS);
        // The frame after: a call put off by the change has run.
        NextFrame();
        QCOMPARE(Window()->activeFocusItem(), there);
        // Nor when the other panel hides what has its keyboard.
        there->setVisible(false);
        NextFrame();
        QCOMPARE(Window()->activeFocusItem(), there);
        there->setVisible(true);
        Panel()->forceActiveFocus();
        QTRY_COMPARE_WITH_TIMEOUT(KeyboardIn(), QString("artifactsShowAll"),
                                  TIMEOUT_MS);
    }

    // New counts change the tabs, not make them anew: the keyboard stays on
    // the one it is on.
    void TheKeyboardStaysOnATabWhenTheCountsChange() {
        Boot(Files(TabsFixture()));
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QQuickItem* tab = nullptr;
        for (QQuickItem* item : ItemsNamed("artifactsTab")) {
            if (Panel()->isAncestorOf(item) &&
                item->property("text").toString().startsWith("Results")) {
                tab = item;
            }
        }
        QVERIFY(tab != nullptr);
        if (tab == nullptr) {
            return;
        }
        tab->forceActiveFocus(Qt::TabFocusReason);
        QTRY_COMPARE_WITH_TIMEOUT(KeyboardIn(), QString("artifactsTab"),
                                  TIMEOUT_MS);
        Publish(Files(Fixture({"a.png", "c.log"})));
        QTRY_COMPARE_WITH_TIMEOUT(
            Tabs(), (QStringList{"Results 0", "All files 2"}), TIMEOUT_MS);
        QCOMPARE(KeyboardIn(), QString("artifactsTab"));
    }

    // A query hides nothing of what the button promises, and Results shows no
    // trace of it: the count of All files is whole, Esc keeps the query.
    void ResultsHaveNoTraceOfTheQuery() {
        Boot(Files(TabsFixture()));
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenAll();
        Type("zzz");
        ClickTab("results");
        QTRY_COMPARE_WITH_TIMEOUT(
            Tabs(), (QStringList{"Results 2", "All files 4"}), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(KeyboardIn(), QString("artifactsList"),
                                  TIMEOUT_MS);
        QTest::keyClick(Window(), Qt::Key_Escape);
        QCOMPARE(Panel()->property("query").toString(), QString("zzz"));
        ClickTab("all");
        QTRY_COMPARE_WITH_TIMEOUT(
            Tabs(), (QStringList{"Results 2", "All files 0"}), TIMEOUT_MS);
        QCOMPARE(In("artifactsFilter")->property("text").toString(),
                 QString("zzz"));
    }

    void ShowAllClearsTheQuery() {
        Boot(Files(FilterFixture()));
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenAll();
        Type("zzz");
        ClickTab("results");
        QTRY_VERIFY_WITH_TIMEOUT(Shown("artifactsShowAll"), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(KeyboardIn(), QString("artifactsShowAll"),
                                  TIMEOUT_MS);
        QTest::keyClick(Window(), Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(
            Tabs(), (QStringList{"Results 0", "All files 5"}), TIMEOUT_MS);
        QCOMPARE(Panel()->property("query").toString(), QString());
    }

    // The filter is of All files: its key in Results goes there.
    void TheFilterKeyOfResultsShowsAllFiles() {
        Boot(Files(TabsFixture()));
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        Choose("b.md");
        QTRY_COMPARE_WITH_TIMEOUT(KeyboardIn(), QString("artifactsList"),
                                  TIMEOUT_MS);
        Press(Qt::Key_F, FILTER_MODIFIERS);
        QTRY_COMPARE_WITH_TIMEOUT(TabNow(), QString("all"), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(KeyboardIn(), QString("artifactsFilter"),
                                  TIMEOUT_MS);
    }

    // A tab kept by an earlier version is a part of All files.
    void ATabOfAnEarlierVersionIsAllFiles_data() {
        QTest::addColumn<QString>("saved");
        QTest::newRow("workspace") << QString("workspace");
        QTest::newRow("agent") << QString("agent");
    }
    void ATabOfAnEarlierVersionIsAllFiles() {
        QFETCH(QString, saved);
        Boot(Files(TabsFixture()));
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        LayoutNode only;
        only.Instance = "list";
        only.Panel = LIST;
        Layout alone;
        alone.Root = std::move(only);
        Shell_->SetLayout(alone);
        QTRY_VERIFY_WITH_TIMEOUT(Panel() == nullptr, TIMEOUT_MS);
        const QFuture<rpc::Result> write = Api_->Store().Patch(
            "artifacts",
            QJsonObject{{"view", QJsonObject{{"artifacts",
                                              QJsonObject{{"tab", saved}}}}}});
        QTRY_VERIFY_WITH_TIMEOUT(write.isFinished(), TIMEOUT_MS);
        QVERIFY(write.result().has_value());
        Shell_->SetLayout(MakeLayout(false, 240));
        QTRY_VERIFY_WITH_TIMEOUT(Panel() != nullptr && Panel()->width() > 300,
                                 TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(TabNow(), QString("all"), TIMEOUT_MS);
    }

    // The filter matches the name, case-blind: the text alone is a substring,
    // with `*` or `?` it is a pattern for the whole name; the groups with no
    // match are hidden and the counts follow.
    void TheFilterMatchesTheNameNotThePath() {
        Boot(Files(FilterFixture()));
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenAll();
        QTRY_COMPARE_WITH_TIMEOUT(Names().size(), 5, TIMEOUT_MS);
        WaitGroups({"work", "sub"});
        const auto shows = [&](const QString& query, const QStringList& names,
                               const QStringList& groups) {
            Query(query);
            QTRY_COMPARE_WITH_TIMEOUT(Names(), names, TIMEOUT_MS);
            WaitGroups(groups);
            QCOMPARE(Tabs().last(), QString("All files %1").arg(names.size()));
        };
        // A substring, in any case.
        shows("PLAN", {"plan-a.md", "plan-b.txt"}, {"work"});
        shows("notes", {"Notes.MD", "Notes2.md"}, {"work", "sub"});
        // The folder is not the name: `sub` is the folder of one file.
        shows("sub", {}, {});
        shows("work", {}, {});
        // A pattern is the whole name: `*.md` ends with .md, `lan*` is not a
        // start, `plan?a*` has one character in the middle.
        shows("*.md", {"Notes.MD", "plan-a.md", "Notes2.md"}, {"work", "sub"});
        shows("lan*", {}, {});
        shows("plan*", {"plan-a.md", "plan-b.txt"}, {"work"});
        shows("plan?a*", {"plan-a.md"}, {"work"});
        shows("plan?", {}, {});
        // The dot is a dot, not any character.
        shows("notes.m*", {"Notes.MD"}, {"work"});
        shows("report*csv", {"report.csv"}, {"work"});
        shows("report*c.v", {}, {});
        // The query is trimmed; an empty one shows everything.
        shows("  plan-b  ", {"plan-b.txt"}, {"work"});
        shows(
            "   ",
            {"Notes.MD", "plan-a.md", "plan-b.txt", "report.csv", "Notes2.md"},
            {"work", "sub"});
    }

    // A filter with no match says so, with the words of the query, and the
    // count of All files is 0.
    void AFilterWithNoMatchSaysSo() {
        Boot(Files(FilterFixture()));
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenAll();
        QTRY_COMPARE_WITH_TIMEOUT(Names().size(), 5, TIMEOUT_MS);
        Query(" zzz ");
        QTRY_VERIFY_WITH_TIMEOUT(Shown("artifactsTabEmpty"), TIMEOUT_MS);
        QCOMPARE(
            In("artifactsTabEmpty")->property("text").toString(),
            QString("No file names match \"zzz\". Esc clears the filter."));
        QCOMPARE(Tabs().last(), QString("All files 0"));
        QVERIFY(Names().isEmpty());
        WaitGroups({});
        QVERIFY(SaveSnapshot(Window(), "no-match"));
        Query("notes");
        QVERIFY(SaveSnapshot(Window(), "match"));
    }

    // A file that the filter hides is not forgotten: the cursor goes to the
    // first match, and the choice comes back with the empty filter, unless
    // another file was chosen meanwhile.
    void TheChoiceThatTheFilterHidesComesBack() {
        Boot(Files(FilterFixture()));
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenAll();
        QTRY_COMPARE_WITH_TIMEOUT(Names().size(), 5, TIMEOUT_MS);
        const auto chosen = [&] {
            return Panel()
                ->property("selected")
                .value<QVariantMap>()
                .value("name")
                .toString();
        };
        Choose("plan-b.txt");
        Query("notes");
        QTRY_COMPARE_WITH_TIMEOUT(chosen(), QString("Notes.MD"), TIMEOUT_MS);
        Query("");
        QTRY_COMPARE_WITH_TIMEOUT(chosen(), QString("plan-b.txt"), TIMEOUT_MS);
        // Another file chosen under the filter stays.
        Query("notes");
        QTRY_COMPARE_WITH_TIMEOUT(chosen(), QString("Notes.MD"), TIMEOUT_MS);
        Choose("Notes2.md");
        Query("");
        QTRY_COMPARE_WITH_TIMEOUT(Names().size(), 5, TIMEOUT_MS);
        QCOMPARE(chosen(), QString("Notes2.md"));
    }

    // In the filter: typing filters at once, Esc clears the text and keeps the
    // keyboard, Esc on the empty field gives it to the list; Down and Enter
    // give it to the list with the query kept. In the list Esc clears the
    // query and keeps the cursor.
    void TheKeysOfTheFilter() {
        Boot(Files(FilterFixture()));
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenAll();
        QTRY_COMPARE_WITH_TIMEOUT(Names().size(), 5, TIMEOUT_MS);
        Type("plan");
        QTRY_COMPARE_WITH_TIMEOUT(
            Names(), (QStringList{"plan-a.md", "plan-b.txt"}), TIMEOUT_MS);
        // The bare keys of the panel are typed, not run: `-` (zoom out) is
        // text.
        Type("-b", "plan-b");
        QCOMPARE(Panel()->property("query").toString(), QString("plan-b"));
        QTest::keyClick(Window(), Qt::Key_Escape);
        QTRY_COMPARE_WITH_TIMEOUT(Panel()->property("query").toString(),
                                  QString(), TIMEOUT_MS);
        QCOMPARE(KeyboardIn(), QString("artifactsFilter"));
        QTRY_COMPARE_WITH_TIMEOUT(Names().size(), 5, TIMEOUT_MS);
        QTest::keyClick(Window(), Qt::Key_Escape);
        QTRY_COMPARE_WITH_TIMEOUT(KeyboardIn(), QString("artifactsList"),
                                  TIMEOUT_MS);
        // Down, then Enter, from the filter with a query.
        UrlSink sink;
        for (const Qt::Key key : {Qt::Key_Down, Qt::Key_Return}) {
            Type("notes");
            QTest::keyClick(Window(), key);
            QTRY_COMPARE_WITH_TIMEOUT(KeyboardIn(), QString("artifactsList"),
                                      TIMEOUT_MS);
            QCOMPARE(Panel()->property("query").toString(), QString("notes"));
            QCOMPARE(Names().size(), 2);
            // Enter did not open the file: that is the key of the list.
            QVERIFY(sink.Urls.isEmpty());
            // Esc in the list clears the query and keeps the keyboard there.
            QTest::keyClick(Window(), Qt::Key_Escape);
            QTRY_COMPARE_WITH_TIMEOUT(Panel()->property("query").toString(),
                                      QString(), TIMEOUT_MS);
            QCOMPARE(KeyboardIn(), QString("artifactsList"));
            QTRY_COMPARE_WITH_TIMEOUT(Names().size(), 5, TIMEOUT_MS);
        }
    }

    // artifacts.filter: the real key puts the keyboard in the field with its
    // text selected, from the list of the panel.
    void TheFilterKeyFocusesTheField() {
        Boot(Files(FilterFixture()));
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenAll();
        QTRY_COMPARE_WITH_TIMEOUT(Names().size(), 5, TIMEOUT_MS);
        Query("pl");
        QTRY_COMPARE_WITH_TIMEOUT(Names().size(), 2, TIMEOUT_MS);
        Choose("plan-b.txt");
        QTRY_COMPARE_WITH_TIMEOUT(KeyboardIn(), QString("artifactsList"),
                                  TIMEOUT_MS);
        Press(Qt::Key_F, FILTER_MODIFIERS);
        QTRY_COMPARE_WITH_TIMEOUT(KeyboardIn(), QString("artifactsFilter"),
                                  TIMEOUT_MS);
        QCOMPARE(In("artifactsFilter")->property("selectedText").toString(),
                 QString("pl"));
    }

    // One stop of Tab on the strip, the current tab; the arrows switch the tab
    // and keep the keyboard on the strip. Tab goes on to the filter and the
    // list.
    void TheTabsAreOneStopAndTheArrowsSwitch() {
        Boot(Files(TabsFixture()));
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QTRY_COMPARE_WITH_TIMEOUT(Tabs().size(), 2, TIMEOUT_MS);
        const auto onTab = [&](const QString& label) {
            QQuickItem* item = Window()->activeFocusItem();
            return item != nullptr && item->objectName() == "artifactsTab" &&
                   item->property("text").toString().startsWith(label);
        };
        QQuickItem* first = nullptr;
        for (QQuickItem* item : ItemsNamed("artifactsTab")) {
            if (Panel()->isAncestorOf(item) &&
                item->property("text").toString().startsWith("Results")) {
                first = item;
            }
        }
        QVERIFY(first != nullptr);
        first->forceActiveFocus(Qt::TabFocusReason);
        QTRY_VERIFY_WITH_TIMEOUT(onTab("Results"), TIMEOUT_MS);
        QTest::keyClick(Window(), Qt::Key_Right);
        QTRY_COMPARE_WITH_TIMEOUT(TabNow(), QString("all"), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(onTab("All files"), TIMEOUT_MS);
        // The buttons of the viewer head lie between the tabs and the filter;
        // the other tab is no stop.
        for (int step = 0; step < 6 && KeyboardIn() != "artifactsFilter";
             ++step) {
            QTest::keyClick(Window(), Qt::Key_Tab);
            QVERIFY(KeyboardIn() != "artifactsTab");
        }
        QCOMPARE(KeyboardIn(), QString("artifactsFilter"));
        QTest::keyClick(Window(), Qt::Key_Tab);
        QTRY_COMPARE_WITH_TIMEOUT(KeyboardIn(), QString("artifactsList"),
                                  TIMEOUT_MS);
        for (int step = 0; step < 8 && !onTab("All files"); ++step) {
            QTest::keyClick(Window(), Qt::Key_Backtab, Qt::ShiftModifier);
        }
        QVERIFY(onTab("All files"));
        // At the end the arrow stays; Home goes to the first.
        QTest::keyClick(Window(), Qt::Key_Right);
        QTest::keyClick(Window(), Qt::Key_Home);
        QTRY_COMPARE_WITH_TIMEOUT(TabNow(), QString("results"), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(onTab("Results"), TIMEOUT_MS);
        QTest::keyClick(Window(), Qt::Key_End);
        QTRY_COMPARE_WITH_TIMEOUT(TabNow(), QString("all"), TIMEOUT_MS);
        QTest::keyClick(Window(), Qt::Key_Left);
        QTRY_COMPARE_WITH_TIMEOUT(TabNow(), QString("results"), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(onTab("Results"), TIMEOUT_MS);
    }

    // The keyboard on the last tab with Right, or on the first with Left, stays
    // there and writes nothing to the store.
    void AnArrowAtTheEndOfTheTabsWritesNothing() {
        Boot(Files(TabsFixture()));
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QTRY_COMPARE_WITH_TIMEOUT(Tabs().size(), 2, TIMEOUT_MS);
        const auto tabItem = [&](const QString& label) {
            for (QQuickItem* item : ItemsNamed("artifactsTab")) {
                if (Panel()->isAncestorOf(item) &&
                    item->property("text").toString().startsWith(label)) {
                    return item;
                }
            }
            return static_cast<QQuickItem*>(nullptr);
        };
        const auto saves = [&] {
            return Panel()->property("tabSaves").toInt();
        };
        QCOMPARE(saves(), 0);
        tabItem("Results")->forceActiveFocus(Qt::TabFocusReason);
        QTest::keyClick(Window(), Qt::Key_Left);
        QCOMPARE(saves(), 0);
        QTest::keyClick(Window(), Qt::Key_Right);
        QTRY_COMPARE_WITH_TIMEOUT(TabNow(), QString("all"), TIMEOUT_MS);
        QCOMPARE(saves(), 1);
        QTest::keyClick(Window(), Qt::Key_Right);
        QCOMPARE(TabNow(), QString("all"));
        QCOMPARE(saves(), 1);
        QVERIFY(tabItem("All files")->hasActiveFocus());
    }

    // The counts that are announced are those of the query just set: they are
    // said after the lists are filtered anew.
    void TheAnnouncementNamesTheCountsOfTheQuery() {
        Boot(Files(TabsFixture()));
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenAll();
        QTRY_COMPARE_WITH_TIMEOUT(Tabs().size(), 2, TIMEOUT_MS);
        const auto said = [&](const QString& query, const QString& text) {
            Query(query);
            QTRY_COMPARE_WITH_TIMEOUT(
                Panel()->property("announcement").toString(), text, TIMEOUT_MS);
        };
        said("md", "2 in All files");
        said("c", "1 in All files");
        said("", "4 in All files");
    }

    // The folder is told by its path, not by its header: the cwd `myproj` and
    // its subfolder `myproj` are two groups, each with its whole path as the
    // tooltip.
    void TwoFoldersWithOneHeaderAreTwoGroups() {
        WorkName_ = "myproj";
        QVERIFY(WriteFile(Work("top.md"), MARKDOWN));
        QVERIFY(WriteFile(Work("myproj/inner.md"), MARKDOWN));
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        Boot(Files({Entry(Work("top.md"), now),
                    Entry(Work("myproj/inner.md"), now - 1000)}));
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenAll();
        QTRY_COMPARE_WITH_TIMEOUT(Names().size(), 2, TIMEOUT_MS);
        WaitGroups({"myproj", "myproj"});
        const QVariantMap info = Panel()->property("groupInfo").toMap();
        QCOMPARE(info.size(), 2);
        QSet<QString> titles;
        for (const QVariant& group : info) {
            titles.insert(group.toMap().value("title").toString());
        }
        QCOMPARE(titles,
                 (QSet<QString>{Canonical(Work()), Canonical(Work("myproj"))}));
    }

    // With a picture chosen the head keeps `Fit` and `100%` as words, and the
    // title still has its 80 at the least width of the panel.
    void ThePictureHeadKeepsTheTitleAtTheLeastWidth() {
        Boot(Files(Fixture({"a-long-name-of-a-file.md", "b.png"})));
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenAll();
        QTRY_COMPARE_WITH_TIMEOUT(Names().size(), 2, TIMEOUT_MS);
        Choose("b.png");
        QTRY_VERIFY_WITH_TIMEOUT(Shown("artifactsFit"), TIMEOUT_MS);
        Shell_->SetLayout(MakeLayout(false, Window()->width() - 330));
        QTRY_VERIFY_WITH_TIMEOUT(Shown("artifactsOpenIcon"), TIMEOUT_MS);
        QVERIFY(Shown("artifactsFit"));
        QVERIFY(Shown("artifactsActualSize"));
        QTRY_VERIFY_WITH_TIMEOUT(In("artifactsViewerTitle")->width() >= 80,
                                 TIMEOUT_MS);
    }

    // Nothing chosen: the text wraps inside the viewer, a frame off the edge,
    // at a large font too.
    void NoFileChosenFitsTheViewerAtALargeFont() {
        QVERIFY(
            WriteFile(Dir_->filePath("config/settings.json"),
                      QJsonDocument(QJsonObject{{"uiFontSize", 26}}).toJson()));
        Boot(Files(FilterFixture()));
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenAll();
        QTRY_COMPARE_WITH_TIMEOUT(Names().size(), 5, TIMEOUT_MS);
        Shell_->SetLayout(MakeLayout(false, Window()->width() - 330));
        Query("zzz");
        QTRY_VERIFY_WITH_TIMEOUT(Shown("artifactsNoChoice"), TIMEOUT_MS);
        QQuickItem* label = In("artifactsNoChoice");
        QTRY_COMPARE_WITH_TIMEOUT(
            label->width(),
            label->parentItem()->width() - 2 * roost::Theme::panelPadding(),
            TIMEOUT_MS);
        // Text.Wrap.
        QCOMPARE(label->property("wrapMode").toInt(), 4);
        QVERIFY(SaveSnapshot(Window(), "no-file-chosen-big"));
    }

    // From 720 wide the list is beside the file, 280 wide; narrower, it is
    // over the file, both as wide as the panel.
    void TheListIsOverTheFileInANarrowPanel() {
        Boot(Files(Fixture({"a.md", "b.md"})));
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenAll();
        QTRY_COMPARE_WITH_TIMEOUT(Names().size(), 2, TIMEOUT_MS);
        ResizePanel(720);
        QTRY_COMPARE_WITH_TIMEOUT(ListColumn().width(), 280.0, TIMEOUT_MS);
        QCOMPARE(InPanel("artifactsViewer").left(), 281.0);
        QCOMPARE(InPanel("artifactsViewer").top(), ListColumn().top());
        QVERIFY(InPanel("artifactsViewerHead").left() > 280);
        ResizePanel(719);
        QTRY_COMPARE_WITH_TIMEOUT(ListColumn().width(), 719.0, TIMEOUT_MS);
        QCOMPARE(InPanel("artifactsViewer").left(), 0.0);
        QCOMPARE(InPanel("artifactsViewer").width(), 719.0);
        QVERIFY(InPanel("artifactsViewerHead").top() > ListColumn().bottom());
        QVERIFY(InPanel("artifactsViewer").top() >=
                InPanel("artifactsViewerHead").bottom());
        QCOMPARE(InPanel("artifactsViewer").bottom(), Panel()->height());
    }

    // Stacked, the list is as high as its rows up to 36% of the panel, then it
    // scrolls; a low panel still shows a row and some of the file.
    void TheStackedListTakesAtMost36Percent() {
        QStringList names;
        for (int i = 0; i < 40; ++i) {
            names.append(QString("file-%1.log").arg(i, 2, 10, QChar('0')));
        }
        const QJsonArray entries = Fixture(names);
        Boot(Files({entries.at(0), entries.at(1)}));
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenAll();
        QTRY_COMPARE_WITH_TIMEOUT(Names().size(), 2, TIMEOUT_MS);
        ResizePanel(500);
        const double cap = qRound(Panel()->height() * 0.36);
        QTRY_VERIFY_WITH_TIMEOUT(ListColumn().height() < cap, TIMEOUT_MS);
        QCOMPARE(ListReal("height"), ListReal("contentHeight"));
        Publish(Files(entries));
        QTRY_COMPARE_WITH_TIMEOUT(ListColumn().height(), cap, TIMEOUT_MS);
        QVERIFY(ListReal("contentHeight") > ListReal("height"));
        // Lower than its least: the list keeps a row, the file some room.
        ResizePanel(500, Window()->minimumHeight());
        QTRY_VERIFY_WITH_TIMEOUT(
            ListReal("height") >= roost::Theme::controlHeight(), TIMEOUT_MS);
        QVERIFY(InPanel("artifactsViewer").height() > 40);
    }

    // Results has no groups: no header of All files stays in it, also after a
    // short list of All files was scrolled.
    void NoGroupHeaderOfAllFilesStaysInResults() {
        BootNotesAtALargeFont();
        if (QTest::currentTestFailed()) {
            return;
        }
        Choose("report.md");
        // A stacked, short list, wide enough for the buttons with words.
        ClickTab("all");
        NextFrame();
        ResizePanel(1500, 500);
        NextFrame();
        ClickTab("results");
        NextFrame();
        NextFrame();
        QVERIFY(Panel()->property("narrow").toBool());
        for (QQuickItem* header : ItemsNamed("artifactsGroup")) {
            QVERIFY2(!header->isVisible(),
                     qPrintable(header->property("text").toString()));
        }
    }

    // The list of the other tab starts at its top; the short list brings
    // the chosen row into view.
    void TheOtherTabShowsTheChosenRow() {
        BootNotesAtALargeFont();
        if (QTest::currentTestFailed()) {
            return;
        }
        Choose("report.md");
        NextFrame();
        NextFrame();
        ClickTab("all");
        NextFrame();
        // The height of the new list settles in the next frames.
        NextFrame();
        NextFrame();
        QVERIFY(ChoiceInView());
    }

    // A chosen row that was scrolled out of view does not pull the list back
    // at a new height.
    void AScrollAwayFromTheChoiceSurvivesANewHeight() {
        QStringList names;
        for (int i = 0; i < 40; ++i) {
            names.append(QString("file-%1.log").arg(i, 2, 10, QChar('0')));
        }
        Boot(Files(Fixture(names)));
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenAll();
        QTRY_COMPARE_WITH_TIMEOUT(Names().isEmpty(), false, TIMEOUT_MS);
        ResizePanel(900);
        Choose("file-00.log");
        QVERIFY(In("artifactsList")->setProperty("contentY", 500.0));
        for (const QSize& size :
             {QSize(600, 720), QSize(600, 500), QSize(900, 720)}) {
            ResizePanel(size.width(), size.height());
            // keepChoice is queued: the frame after it.
            NextFrame();
            QCOMPARE(ListReal("contentY"), 500.0);
        }
    }

    // The least height is the same on both tabs, the threshold and the list
    // grow with the font, and the filter joins the tabs where it fits.
    void TheNarrowLayoutGrowsWithTheFontAndKeepsItsLeast() {
        QVERIFY(
            WriteFile(Dir_->filePath("config/settings.json"),
                      QJsonDocument(QJsonObject{{"uiFontSize", 26}}).toJson()));
        Boot(Files(TabsFixture()));
        if (QTest::currentTestFailed()) {
            return;
        }
        Window()->resize(1900, 900);
        OpenAll();
        const int below = Panel()->property("stackedBelow").toInt();
        QVERIFY(below > 720);
        ResizePanel(below, 900);
        QTRY_VERIFY_WITH_TIMEOUT(ListColumn().width() > 280, TIMEOUT_MS);
        QVERIFY(ListColumn().width() < below);
        ResizePanel(below - 1, 900);
        QTRY_COMPARE_WITH_TIMEOUT(ListColumn().width(), double(below - 1),
                                  TIMEOUT_MS);
        // Room for the filter beside the tabs, then none.
        QVERIFY(InPanel("artifactsFilter").left() >
                InPanel("artifactsTabs").right());
        ResizePanel(int(Panel()->property("minimumWidth").toDouble()), 900);
        QTRY_VERIFY_WITH_TIMEOUT(InPanel("artifactsFilter").top() >
                                     InPanel("artifactsTabs").bottom(),
                                 TIMEOUT_MS);
        // Here the filter has its own line, so All files needs the more.
        const double least = Panel()->property("minimumHeight").toDouble();
        ClickTab("results");
        QTRY_COMPARE_WITH_TIMEOUT(TabNow(), QString("results"), TIMEOUT_MS);
        NextFrame();
        QCOMPARE(Panel()->property("minimumHeight").toDouble(), least);
    }

    // Across 720 and back the items are the same: the choice, the scroll of the
    // list, the scale of the picture, the query and the keyboard stay.
    void TheLayoutChangeKeepsChoiceScrollScaleQueryAndKeyboard() {
        QStringList names;
        for (int i = 0; i < 40; ++i) {
            names.append(QString("shot-%1.png").arg(i, 2, 10, QChar('0')));
        }
        Boot(Files(Fixture(names)));
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenAll();
        QTRY_VERIFY_WITH_TIMEOUT(!Names().isEmpty(), TIMEOUT_MS);
        ResizePanel(900);
        Type("shot");
        Choose("shot-20.png");
        QTRY_VERIFY_WITH_TIMEOUT(
            TheImage() != nullptr && TheImage()->implicitWidth() == 200,
            TIMEOUT_MS);
        QVERIFY(
            QMetaObject::invokeMethod(Panel(), "setZoom", Q_ARG(QVariant, 3)));
        QQuickItem* const list = In("artifactsList");
        list->forceActiveFocus();
        QTRY_COMPARE_WITH_TIMEOUT(KeyboardIn(), QString("artifactsList"),
                                  TIMEOUT_MS);
        const double scrolled = ListReal("contentY");
        QVERIFY(scrolled > 0);
        QQuickItem* const held = Window()->activeFocusItem();
        for (const int width : {600, 900}) {
            ResizePanel(width);
            QTRY_COMPARE_WITH_TIMEOUT(ListColumn().width(),
                                      width < 720 ? width : 280.0, TIMEOUT_MS);
            QCOMPARE(Panel()->property("selectedPath").toString(),
                     Canonical(Work("shot-20.png")));
            QCOMPARE(ListReal("contentY"), scrolled);
            QCOMPARE(Panel()->property("imageScale").toDouble(), 3.0);
            QCOMPARE(Panel()->property("query").toString(), QString("shot"));
            QCOMPARE(Window()->activeFocusItem(), held);
        }
        // A short list keeps the chosen row in view: here it is the last one
        // in view (ListView.End), which a lower list would cut off.
        ResizePanel(600);
        QVERIFY(QMetaObject::invokeMethod(list, "positionViewAtIndex",
                                          Q_ARG(int, 20), Q_ARG(int, 2)));
        NextFrame();
        ResizePanel(600, Window()->minimumHeight());
        QTRY_VERIFY_WITH_TIMEOUT(
            [&] {
                for (QQuickItem* row : ItemsNamed("artifactsRow")) {
                    if (row->property("current").toBool()) {
                        const QRectF at = row->mapRectToItem(
                            list, QRectF(0, 0, row->width(), row->height()));
                        return at.top() >= 0 && at.bottom() <= list->height();
                    }
                }
                return false;
            }(),
            TIMEOUT_MS);
        ResizePanel(900);
        // And in the filter.
        QQuickItem* const filter = In("artifactsFilter");
        filter->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(filter->hasActiveFocus(), TIMEOUT_MS);
        ResizePanel(600);
        QVERIFY(filter->hasActiveFocus());
    }

    // The tab chosen is kept in the document of the plugin under the id of the
    // panel; a panel made anew shows it, and the query is not kept.
    void TheChosenTabIsKept() {
        Boot(Files(TabsFixture()));
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QTRY_COMPARE_WITH_TIMEOUT(Tabs().size(), 2, TIMEOUT_MS);
        QCOMPARE(SavedTab(), QString());
        ClickTab("all");
        QTRY_COMPARE_WITH_TIMEOUT(SavedTab(), QString("all"), TIMEOUT_MS);
        Query("zzz");
        // The panel goes and comes again: a new one reads the document.
        LayoutNode only;
        only.Instance = "list";
        only.Panel = LIST;
        Layout alone;
        alone.Root = std::move(only);
        Shell_->SetLayout(alone);
        QTRY_VERIFY_WITH_TIMEOUT(Panel() == nullptr, TIMEOUT_MS);
        Shell_->SetLayout(MakeLayout(false, 250));
        QTRY_VERIFY_WITH_TIMEOUT(Panel() != nullptr && Panel()->width() > 300,
                                 TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(TabNow(), QString("all"), TIMEOUT_MS);
        QCOMPARE(Panel()->property("query").toString(), QString());
    }

    // The buttons with words are pictures when the title would be left with
    // less than 80; with room they have their words.
    void TheViewerButtonsAreIconsWhenTheHeadIsNarrow() {
        Boot(Files(Fixture({"a-long-name-of-a-file.md", "b.png"})));
        if (QTest::currentTestFailed()) {
            return;
        }
        // The slot of the list is at least its minimum, which grows with the
        // font: the window is wide enough for the words at any of them.
        Window()->resize(1040, Window()->height());
        OpenAll();
        QTRY_COMPARE_WITH_TIMEOUT(Names().size(), 2, TIMEOUT_MS);
        // A picture: `Fit` and `100%` are in the head too.
        Choose("b.png");
        QTRY_VERIFY_WITH_TIMEOUT(Shown("artifactsFit"), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Shown("artifactsOpen"), TIMEOUT_MS);
        QVERIFY(Shown("artifactsReveal"));
        QVERIFY(!Shown("artifactsOpenIcon"));
        QVERIFY(!Shown("artifactsRevealIcon"));
        // The head with the words would leave the title 72: below 80, so the
        // buttons are pictures, though the title is not yet squeezed to
        // nothing. In a narrow panel the head is as wide as the panel.
        const double words =
            In("artifactsViewerHead")->property("wordsWidth").toDouble();
        QVERIFY(words > 0);
        ResizePanel(int(words) + 120);
        QTRY_VERIFY_WITH_TIMEOUT(Shown("artifactsOpenIcon"), TIMEOUT_MS);
        QVERIFY(!Shown("artifactsOpen"));
        // With the words 80 would be there: a head 40 wider keeps them.
        ResizePanel(int(words) + 176);
        QTRY_VERIFY_WITH_TIMEOUT(Shown("artifactsOpen"), TIMEOUT_MS);
        QVERIFY(!Shown("artifactsOpenIcon"));
        Window()->resize(1040, Window()->height());
        // The slot of the list is wide: the panel is left with its least.
        Shell_->SetLayout(MakeLayout(false, Window()->width() - 330));
        QTRY_VERIFY_WITH_TIMEOUT(Shown("artifactsOpenIcon"), TIMEOUT_MS);
        QVERIFY(Shown("artifactsRevealIcon"));
        QVERIFY(!Shown("artifactsOpen"));
        QVERIFY(!Shown("artifactsReveal"));
        // The title keeps its 80.
        QTRY_VERIFY_WITH_TIMEOUT(In("artifactsViewerTitle")->width() >= 80,
                                 TIMEOUT_MS);
        // The icon does what the word did.
        UrlSink sink;
        QQuickItem* icon = In("artifactsRevealIcon");
        const QPointF center =
            icon->mapToScene(QPointF(icon->width() / 2, icon->height() / 2));
        QTest::mouseClick(Window(), Qt::LeftButton, Qt::NoModifier,
                          center.toPoint());
        QTRY_COMPARE_WITH_TIMEOUT(sink.Urls, (QStringList{Canonical(Work())}),
                                  TIMEOUT_MS);
        QVERIFY(SaveSnapshot(Window(), "narrow-head"));
    }

    // Pictures of Results, All files and the empty Results, at the usual and
    // the least width, in
    // ROOST_TEST_SNAPSHOTS, for a person to look at; nothing is checked.
    void PicturesOfTheFilesTabs_data() {
        QTest::addColumn<QString>("look");
        QTest::newRow("light") << QString("light");
        QTest::newRow("dark") << QString("dark");
        QTest::newRow("bigfont") << QString("bigfont");
    }
    void PicturesOfTheFilesTabs() {
        QFETCH(QString, look);
        std::optional<ScopedEnv> themeFile;
        QJsonObject settings;
        if (look == "dark") {
            QVERIFY(WriteFile(Dir_->filePath("dark-theme.json"), DARK_THEME));
            settings["theme"] = "test";
            themeFile.emplace("ROOST_TEST_THEME_FILE",
                              Dir_->filePath("dark-theme.json").toUtf8());
        }
        if (look == "bigfont") {
            settings["uiFontSize"] = 26;
        }
        QVERIFY(WriteFile(Dir_->filePath("config/settings.json"),
                          QJsonDocument(settings).toJson()));
        WorkName_ = "notes";
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        QJsonArray list;
        QJsonArray plain;
        int age = 0;
        const QString job = Dir_->filePath("home/.claude/jobs/" + ONE);
        const auto add = [&](const QString& path, const QByteArray& content,
                             bool result, bool plan = false) {
            if (path.endsWith(".png")) {
                QVERIFY(QDir().mkpath(QFileInfo(path).absolutePath()));
                QVERIFY(SavePicture(path, 480, 300));
            } else {
                QVERIFY(WriteFile(path, content));
            }
            const QJsonObject entry =
                Entry(path, now - 1000 * 60 * 7 * age++, plan,
                      path.startsWith(job + "/") ? path.mid(int(job.size()) + 1)
                                                 : QString());
            list.append(result ? Result(entry) : entry);
            QJsonObject unmarked = entry;
            unmarked.remove("result");
            plain.append(unmarked);
        };
        add(Dir_->filePath("home/.claude/plans/cozy-mapping-lantern.md"),
            MARKDOWN, true, true);
        add(Work("docs/backup-report.md"), MARKDOWN, true);
        add(Work("shots/backup-time.png"), {}, true);
        add(Work("shots/backup-size-of-every-night-in-a-month.png"), {}, true);
        add(Work("docs/setup.md"), MARKDOWN, false);
        add(Work("build/LastTestsFailed.log"), LOG_TEXT, false);
        add(job + "/tmp/notes.txt", LOG_TEXT, false);
        Boot(Files(list));
        if (QTest::currentTestFailed()) {
            return;
        }
        // At a large font the window is wider than 1040: its own size then.
        const auto usual = [&] {
            Window()->resize(qMax(1040, Window()->minimumWidth()),
                             qMax(720, Window()->minimumHeight()));
        };
        usual();
        Open();
        QTRY_COMPARE_WITH_TIMEOUT(Names().size(), 4, TIMEOUT_MS);
        const auto shot = [&](const QString& step) {
            // An Icon reads its picture off the GUI thread (status 1 is
            // Image.Ready).
            QTRY_VERIFY_WITH_TIMEOUT(
                [&] {
                    for (QQuickItem* icon : ItemsNamed("artifactsIcon")) {
                        if (icon->isVisible() &&
                            icon->property("status").toInt() != 1) {
                            return false;
                        }
                    }
                    return true;
                }(),
                TIMEOUT_MS);
            NextFrame();
            NextFrame();
            QVERIFY(SaveSnapshot(Window(), look + "-" + step));
        };
        Choose("backup-report.md");
        shot("1-results");
        ClickTab("all");
        shot("2-all");
        // The least width of the panel.
        Window()->resize(int(SlotByInstance("list")->width() + 1 +
                             Panel()->property("minimumWidth").toDouble()),
                         Window()->height());
        shot("3-all-least");
        ClickTab("results");
        shot("4-results-least");
        Publish(Files(plain));
        QTRY_VERIFY_WITH_TIMEOUT(Shown("artifactsShowAll"), TIMEOUT_MS);
        shot("5-empty-least");
        usual();
        shot("6-empty");
    }

    // An agent writes the document: a link opens a web page, a mail or a file
    // that the panel shows itself, never a program.
    void ALinkOpensOnlyWhatTheViewerMayOpen() {
        QVERIFY(WriteFile(Work("notes.md"), "n\n"));
        QVERIFY(WriteFile(Work("sub/keep.txt"), "k\n"));
        QVERIFY(SavePicture(Work("pic.png"), 8, 8));
        QVERIFY(WriteFile(Work("run.command"), "#!/bin/sh\n"));
        QVERIFY(WriteFile(Work("page.html"), "<p>x</p>\n"));
        QVERIFY(WriteFile(Work("X.app/Contents/Info.plist"), "x\n"));
        QVERIFY(QDir().mkpath(Work("folder.md")));
        QVERIFY(QFile::link(Work("run.command"), Work("trick.md")));
        QVERIFY(QFile::link(Work("notes.md"), Work("alias.md")));
        ShowMarkdown("x\n");
        if (QTest::currentTestFailed()) {
            return;
        }
        LinkSink sink;
        QQuickItem* const text = In("artifactsMarkdown");
        const auto click = [&](const QString& link) {
            sink.Urls.clear();
            QMetaObject::invokeMethod(text, "linkActivated",
                                      Q_ARG(QString, link));
            // The handler is called before openUrlExternally returns.
            return sink.Urls.join(' ');
        };
        const QStringList refused{
            QUrl::fromLocalFile(Work("X.app")).toString(),
            QUrl::fromLocalFile(Work("notes.md")).toString(),
            "smb://host/share",
            "vscode://file/etc/hosts",
            "javascript:alert(1)",
            "//host/notes.md",
            Work("notes.md"),
            "run.command",
            "setup%2Ecommand",
            "run%2Ecommand",
            "run.command?.md",
            "run.command#.md",
            "run.command.",
            "run.command%20",
            "RUN.COMMAND",
            "trick.md",
            "X.app",
            "page.html",
            "folder.md",
            "missing.md",
            "#anchor"};
        for (const QString& link : refused) {
            QCOMPARE(link + " -> " + click(link), link + " -> ");
        }
        const QString notes = Canonical(Work("notes.md"));
        const std::pair<QString, QString> opened[] = {
            {"notes.md", notes},
            {"notes%2Emd#part", notes},
            {"notes.md?x=1", notes},
            {"sub/../notes.md", notes},
            {"alias.md", notes},
            {"sub/keep.txt", Canonical(Work("sub/keep.txt"))},
            {"pic.png", Canonical(Work("pic.png"))},
            {"https://example.com/x", "https://example.com/x"},
            {"http://example.com/x", "http://example.com/x"},
            {"mailto:a@example.com", "mailto:a@example.com"}};
        for (const auto& [link, url] : opened) {
            QCOMPARE(link + " -> " + click(link), link + " -> " + url);
        }
    }

    // A table keeps its distance, the indent of a list is that of the mockup.
    void TheNeighboursOfADocumentDoNotTouch() {
        ShowMarkdown(NEIGHBOURS);
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_VERIFY_WITH_TIMEOUT(Gap("compresses", "Run") >= 0, TIMEOUT_MS);
        // Between lines of text: the margin of the table and the padding of a
        // cell; 5 without the margin.
        QTRY_VERIFY_WITH_TIMEOUT(Gap("compresses", "Run") >= 10, TIMEOUT_MS);
        QVERIFY2(Gap("1.3 GB", "After the table") >= 10,
                 qPrintable(QString::number(Gap("1.3 GB", "After the table"))));
        QVERIFY(Gap("After the table", "the item before") >= 4);
    }

    void AListIsIndentedByTheScaleOfTheWindow() {
        ShowMarkdown(NEIGHBOURS);
        if (QTest::currentTestFailed()) {
            return;
        }
        const int indent = Panel()->property("listIndent").isValid()
                               ? Panel()->property("listIndent").toInt()
                               : 20;
        QVERIFY(indent % 4 == 0 && indent >= 16 && indent <= 24);
        QTRY_VERIFY_WITH_TIMEOUT(LeftOf("Attachments") >= 0, TIMEOUT_MS);
        const double margin = LeftOf("After the table");
        QTRY_COMPARE_WITH_TIMEOUT(LeftOf("Attachments") - margin,
                                  double(indent), TIMEOUT_MS);
        QCOMPARE(LeftOf("nested:") - margin, double(2 * indent));
        QCOMPARE(LeftOf("and every archive") - margin, double(3 * indent));
    }

    // What is wider than the column is reached sideways, and its links are
    // clicked there; an ordinary document does not move sideways.
    void WhatIsWiderThanTheColumnIsReachedSideways() {
        ShowMarkdown(DOCUMENT + "\n- in a list ![p](chart.png)\n");
        if (QTest::currentTestFailed()) {
            return;
        }
        QQuickItem* const view = In("artifactsMarkdownView");
        QQuickItem* const text = In("artifactsMarkdown");
        QTRY_VERIFY_WITH_TIMEOUT(text->property("contentHeight").toReal() > 300,
                                 TIMEOUT_MS);
        NextFrame();
        QCOMPARE(view->property("contentWidth").toReal(), view->width());
        QVERIFY(!Shown("artifactsMarkdownSidewaysBar"));

        QVERIFY(WriteFile(Work("doc.md"), PICTURE_TABLE));
        Publish(Files({Entry(Work("doc.md"),
                             QDateTime::currentMSecsSinceEpoch() + 500)}));
        QTRY_VERIFY_WITH_TIMEOUT(BlockOf("the nightly job").isValid(),
                                 TIMEOUT_MS);
        NextFrame();
        QCOMPARE(view->property("contentWidth").toReal(), view->width());
        // The text beside the pictures is not broken into letters.
        QCOMPARE(
            BlockOf("the nightly job").layout()->lineAt(0).textLength() > 4,
            true);

        QVERIFY(WriteFile(Work("doc.md"), WideTable()));
        Publish(Files({Entry(Work("doc.md"),
                             QDateTime::currentMSecsSinceEpoch() + 1000)}));
        QTRY_VERIFY_WITH_TIMEOUT(
            view->property("contentWidth").toReal() > view->width() + 100,
            TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Shown("artifactsMarkdownSidewaysBar"),
                                 TIMEOUT_MS);
        // The end of the table is inside the content.
        QVERIFY(view->property("contentWidth").toReal() >=
                text->x() + Document()->size().width());
        // The link of the last cell, scrolled into view, takes a click.
        const QTextBlock cell = BlockOf("far");
        QVERIFY(cell.isValid());
        QRectF place;
        QVERIFY(QMetaObject::invokeMethod(text, "positionToRectangle",
                                          Q_RETURN_ARG(QRectF, place),
                                          Q_ARG(int, cell.position() + 1)));
        QVERIFY(place.x() > view->width());
        view->setProperty("contentX", view->property("contentWidth").toReal() -
                                          view->width());
        NextFrame();
        LinkSink sink;
        QTest::mouseClick(
            Window(), Qt::LeftButton, Qt::NoModifier,
            text->mapToScene(place.center() + QPointF(3, 0)).toPoint());
        QTRY_COMPARE_WITH_TIMEOUT(
            sink.Urls, QStringList{"https://example.com/far"}, TIMEOUT_MS);
    }

    // An agent goes on writing its report while it is read.
    void AFileWrittenAgainKeepsThePlaceAndTheSelection() {
        QVERIFY(WriteFile(Work("other.md"), LongReport()));
        ShowMarkdown(LongReport());
        if (QTest::currentTestFailed()) {
            return;
        }
        Publish(
            Files({Entry(Work("doc.md"), QDateTime::currentMSecsSinceEpoch()),
                   Entry(Work("other.md"), 1000)}));
        QTRY_COMPARE_WITH_TIMEOUT(Names().size(), 2, TIMEOUT_MS);
        QQuickItem* const view = In("artifactsMarkdownView");
        QQuickItem* const text = In("artifactsMarkdown");
        QTRY_VERIFY_WITH_TIMEOUT(
            view->property("contentHeight").toReal() > view->height() + 400,
            TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(BlockOf("number 12.").isValid(), TIMEOUT_MS);
        const int from = BlockOf("number 12.").position();
        SelectText(from, from + 19);
        const QString selected = text->property("selectedText").toString();
        QCOMPARE(selected, QString("Paragraph number 12"));
        view->setProperty("contentY", 300.0);

        QVERIFY(WriteFile(Work("doc.md"), LongReport() + "The new end.\n"));
        Publish(Files(
            {Entry(Work("doc.md"), QDateTime::currentMSecsSinceEpoch() + 1000),
             Entry(Work("other.md"), 1000)}));
        QTRY_VERIFY_WITH_TIMEOUT(BlockOf("The new end.").isValid(), TIMEOUT_MS);
        QCOMPARE(view->property("contentY").toReal(), 300.0);
        QCOMPARE(text->property("selectedText").toString(), selected);
        // Another file starts at its top.
        Choose("other.md");
        QTRY_COMPARE_WITH_TIMEOUT(view->property("contentY").toReal(), 0.0,
                                  TIMEOUT_MS);
    }

    void ACutPictureLeavesItsAltText() {
        ShowMarkdown(
            "Before ![Chart of a < b & c](http://example.invalid/x.png) and "
            "![](shots/missing%20one.png) after.\n");
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_VERIFY_WITH_TIMEOUT(Document() != nullptr, TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(
            Document()->toPlainText(),
            QString("Before Chart of a < b & c and missing one.png after."),
            TIMEOUT_MS);
        QVERIFY(Pictures().isEmpty());
        const QColor muted = InQml("Roost.theme.textMuted").value<QColor>();
        QCOMPARE(FormatOf("Chart of").foreground().color(), muted);
        QCOMPARE(FormatOf("missing one").foreground().color(), muted);
    }

    // The theme and the size of the font change under an open document.
    void TheDocumentFollowsTheThemeAndTheFont() {
        QVERIFY(WriteFile(Dir_->filePath("dark-theme.json"), DARK_THEME));
        const ScopedEnv themeFile("ROOST_TEST_THEME_FILE",
                                  Dir_->filePath("dark-theme.json").toUtf8());
        ShowMarkdown(DOCUMENT);
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_VERIFY_WITH_TIMEOUT(FormatOf("setup guide").isAnchor(),
                                 TIMEOUT_MS);
        // The code is coloured: no other change of the HTML is on its way.
        QTRY_COMPARE_WITH_TIMEOUT(FormatOf("then").foreground().color(),
                                  InQml("Roost.theme.accent").value<QColor>(),
                                  TIMEOUT_MS);
        const QColor light = FormatOf("setup guide").foreground().color();
        QQuickItem* const text = In("artifactsMarkdown");
        const double height = text->property("contentHeight").toReal();
        const int from = BlockOf("The last five").position();
        SelectText(from, from + 13);

        auto* theme = qvariant_cast<QObject*>(InQml("Roost.theme"));
        QVERIFY(theme != nullptr);
        static_cast<Theme*>(theme)->follow(
            QJsonObject{{"theme", "test"}, {"uiFontSize", 24}});
        QTRY_VERIFY_WITH_TIMEOUT(
            FormatOf("setup guide").foreground().color() != light, TIMEOUT_MS);
        QCOMPARE(FormatOf("setup guide").foreground().color(),
                 InQml("Roost.theme.accent").value<QColor>());
        QTRY_VERIFY_WITH_TIMEOUT(
            text->property("contentHeight").toReal() > height, TIMEOUT_MS);
        QCOMPARE(text->property("selectedText").toString(),
                 QString("The last five"));
        QCOMPARE(Document()->indentWidth(),
                 double(Panel()->property("listIndent").toInt()));
    }

    // The keyboard is in a selected document whose file goes.
    void TheKeyboardOfADocumentThatIsGoneStaysInThePanel() {
        QVERIFY(WriteFile(Work("other.md"), "other\n"));
        ShowMarkdown("Some words.\n");
        if (QTest::currentTestFailed()) {
            return;
        }
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        Publish(
            Files({Entry(Work("doc.md"), now), Entry(Work("other.md"), 1000)}));
        QTRY_COMPARE_WITH_TIMEOUT(Names().size(), 2, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(BlockOf("Some words").isValid(), TIMEOUT_MS);
        QQuickItem* const text = In("artifactsMarkdown");
        SelectText(0, 4);
        QTRY_VERIFY_WITH_TIMEOUT(text->hasActiveFocus(), TIMEOUT_MS);

        QVERIFY(WriteFile(Work("page.html"), "x"));
        Publish(Files({Entry(Work("page.html"), 2000)}));
        QTRY_COMPARE_WITH_TIMEOUT(Kind(), QString("external"), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(KeyboardIn(), QString("artifactsList"),
                                  TIMEOUT_MS);

        Publish(Files({Entry(Work("doc.md"), now)}));
        QTRY_VERIFY_WITH_TIMEOUT(BlockOf("Some words").isValid(), TIMEOUT_MS);
        SelectText(0, 4);
        QTRY_VERIFY_WITH_TIMEOUT(text->hasActiveFocus(), TIMEOUT_MS);
        Publish(Files({}));
        QTRY_COMPARE_WITH_TIMEOUT(Kind(), QString(), TIMEOUT_MS);
        const auto inPanel = [this] {
            for (QQuickItem* item = Window()->activeFocusItem();
                 item != nullptr; item = item->parentItem()) {
                if (item == Panel()) {
                    return item->isVisible();
                }
            }
            return false;
        };
        QTRY_VERIFY_WITH_TIMEOUT(inPanel(), TIMEOUT_MS);
        QVERIFY(Window()->activeFocusItem()->isVisible());
    }

    // The colours and fonts of a Markdown file are those of the theme.
    void AMarkdownFileIsDrawnInTheTheme_data() {
        QTest::addColumn<bool>("dark");
        QTest::newRow("light") << false;
        QTest::newRow("dark") << true;
    }
    void AMarkdownFileIsDrawnInTheTheme() {
        QFETCH(bool, dark);
        std::optional<ScopedEnv> themeFile;
        if (dark) {
            QVERIFY(WriteFile(Dir_->filePath("dark-theme.json"), DARK_THEME));
            QVERIFY(WriteFile(Dir_->filePath("config/settings.json"),
                              R"({"theme":"test"})"));
            themeFile.emplace("ROOST_TEST_THEME_FILE",
                              Dir_->filePath("dark-theme.json").toUtf8());
        }
        ShowMarkdown(DOCUMENT);
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_VERIFY_WITH_TIMEOUT(FormatOf("setup guide").isAnchor(),
                                 TIMEOUT_MS);
        const QColor accent = InQml("Roost.theme.accent").value<QColor>();
        QVERIFY(accent.isValid());
        QCOMPARE(FormatOf("setup guide").foreground().color(), accent);

        const QFontMetricsF code(
            FormatOf("archive.cpp").font().resolve(Document()->defaultFont()));
        QCOMPARE(code.horizontalAdvance(u'i'), code.horizontalAdvance(u'W'));

        // Level 1 is groupFont, the ones below rowFont in DemiBold.
        const auto size = [this](const QFont& font) {
            return QFontInfo(font.resolve(Document()->defaultFont()))
                .pixelSize();
        };
        const QFont group = InQml("Roost.theme.groupFont").value<QFont>();
        const QFont row = InQml("Roost.theme.rowFont").value<QFont>();
        QCOMPARE(size(FormatOf("Backup report").font()), size(group));
        QCOMPARE(size(FormatOf("How to check").font()), size(row));
        QCOMPARE(FormatOf("How to check").fontWeight(),
                 static_cast<int>(QFont::DemiBold));
        QCOMPARE(FormatOf("How to check").foreground().color(),
                 InQml("Roost.theme.textStrong").value<QColor>());

        // The code is coloured when its thread is done, and lies on a plate.
        QTRY_COMPARE_WITH_TIMEOUT(FormatOf("then").foreground().color(), accent,
                                  TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(ItemsNamed("artifactsCodeBackground").size(),
                                  2, TIMEOUT_MS);
    }

    void TheLineOfADocumentIsNotLongerThanTheReadableColumns() {
        ShowMarkdown(DOCUMENT);
        if (QTest::currentTestFailed()) {
            return;
        }
        Window()->resize(1800, 720);
        QQuickItem* const view = In("artifactsMarkdownView");
        const QFontMetricsF row(InQml("Roost.theme.rowFont").value<QFont>());
        const double most =
            std::ceil(Theme::readableColumns() * row.averageCharWidth());
        QTRY_VERIFY_WITH_TIMEOUT(view->width() > most + 100, TIMEOUT_MS);
        QQuickItem* const text = In("artifactsMarkdown");
        // FontMetrics of QML rounds as QFontMetricsF does, to a letter.
        QTRY_VERIFY_WITH_TIMEOUT(text->width() <= most + 1, TIMEOUT_MS);
        QVERIFY(text->width() > most - 2);
        // In the middle of the viewer.
        QTRY_VERIFY_WITH_TIMEOUT(
            std::abs(text->x() - (view->width() - text->width()) / 2) <= 1,
            TIMEOUT_MS);
    }

    // A picture beside the file is shown, a remote one is not asked for.
    void APictureBesideTheFileIsShownAndARemoteOneIsNotAsked() {
        QTcpServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost, 0));
        const QByteArray remote =
            "127.0.0.1:" + QByteArray::number(server.serverPort());
        QVERIFY(QDir().mkpath(Work("shots")));
        QVERIFY(SavePicture(Work("shots/time of run.png"), 2000, 200));
        ShowMarkdown("![a](shots/time%20of%20run.png)\n\n![b](http://" +
                     remote + "/x.png)\n\n![c](//" + remote +
                     "/y.png)\n\n![d][far]\n\n![e](missing.png)\n\n"
                     "<img src=\"http://" +
                     remote + "/z.png\">\n\nend\n\n[far]: http://" + remote +
                     "/w.png\n");
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_COMPARE_WITH_TIMEOUT(
            Pictures(),
            (QStringList{
                QUrl::fromLocalFile(Canonical(Work("shots/time of run.png")))
                    .toString(QUrl::FullyEncoded)}),
            TIMEOUT_MS);
        // The local picture is loaded and laid out, no wider than the line:
        // 2000 x 200 as it is would be 200 high.
        QQuickItem* const text = In("artifactsMarkdown");
        QTRY_VERIFY_WITH_TIMEOUT(
            text->property("contentWidth").toReal() <= text->width() &&
                text->property("contentHeight").toReal() > 40,
            TIMEOUT_MS);
        NextFrame();
        QVERIFY(!server.hasPendingConnections());
    }

    // The text is selected and copied by the keys.
    void TheTextOfADocumentIsSelectedAndCopied() {
        ShowMarkdown("Copy **this** line.\n");
        if (QTest::currentTestFailed()) {
            return;
        }
        QQuickItem* const text = In("artifactsMarkdown");
        QVERIFY(text->property("readOnly").toBool());
        QVERIFY(text->property("selectByMouse").toBool());
        QGuiApplication::clipboard()->clear();
        QTRY_VERIFY_WITH_TIMEOUT(
            Document() != nullptr &&
                Document()->toPlainText() == "Copy this line.",
            TIMEOUT_MS);
        // A selection by the mouse takes the keyboard, so Copy reaches it.
        const QPoint from = text->mapToScene(QPointF(1, 6)).toPoint();
        const QPoint to =
            text->mapToScene(QPointF(text->width() - 1, 6)).toPoint();
        QTest::mousePress(Window(), Qt::LeftButton, Qt::NoModifier, from);
        QTest::mouseMove(Window(), to);
        QTest::mouseRelease(Window(), Qt::LeftButton, Qt::NoModifier, to);
        QTRY_VERIFY_WITH_TIMEOUT(text->hasActiveFocus(), TIMEOUT_MS);
        QTest::keySequence(Window(), QKeySequence::Copy);
        QTRY_COMPARE_WITH_TIMEOUT(QGuiApplication::clipboard()->text(),
                                  QString("Copy this line."), TIMEOUT_MS);
    }

    // The renderer is a static library in two plugins: both modules load in
    // one process, each colours code, and nothing warns.
    void BothModulesOfTheRendererColourCode() {
        ShowMarkdown("x\n");
        if (QTest::currentTestFailed()) {
            return;
        }
        QQmlComponent component(qmlEngine(Panel()));
        component.setData(R"(
import QtQuick
import RoostChat as Chat
import RoostArtifacts as Artifacts
QtObject {
    readonly property var colors: ({"keyword": "#ff0000"})
    function html(renderer, revision) {
        return renderer.html("```sh\nif true; then :; fi\n```", Qt.application.font, Qt.application.font, colors, 12, 24);
    }
    readonly property string chat: html(Chat.ChatMarkdown, Chat.ChatMarkdown.revision)
    readonly property string artifacts: html(Artifacts.ChatMarkdown, Artifacts.ChatMarkdown.revision)
}
)",
                          QUrl("qrc:/both.qml"));
        const std::unique_ptr<QObject> both(component.create());
        QVERIFY2(both != nullptr, qPrintable(component.errorString()));
        QTRY_VERIFY_WITH_TIMEOUT(
            both->property("chat").toString().contains("#ff0000"), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(
            both->property("artifacts").toString().contains("#ff0000"),
            TIMEOUT_MS);
    }

    // Pictures of a document in ROOST_TEST_SNAPSHOTS, for a person to look
    // at; nothing is checked.
    void PicturesOfADocument_data() {
        QTest::addColumn<bool>("dark");
        QTest::addColumn<int>("font");
        QTest::newRow("light") << false << 0;
        QTest::newRow("dark") << true << 0;
        QTest::newRow("light-big") << false << 26;
        QTest::newRow("dark-big") << true << 26;
    }
    void PicturesOfADocument() {
        QFETCH(bool, dark);
        QFETCH(int, font);
        std::optional<ScopedEnv> themeFile;
        QJsonObject settings;
        if (dark) {
            QVERIFY(WriteFile(Dir_->filePath("dark-theme.json"), DARK_THEME));
            settings["theme"] = "test";
            themeFile.emplace("ROOST_TEST_THEME_FILE",
                              Dir_->filePath("dark-theme.json").toUtf8());
        }
        if (font != 0) {
            settings["uiFontSize"] = font;
        }
        QVERIFY(WriteFile(Dir_->filePath("config/settings.json"),
                          QJsonDocument(settings).toJson()));
        ShowMarkdown(DOCUMENT);
        if (QTest::currentTestFailed()) {
            return;
        }
        const auto shot = [&](const QString& step, int width, int height) {
            Window()->resize(width, height);
            QTRY_COMPARE_WITH_TIMEOUT(Window()->contentItem()->width(),
                                      double(width), TIMEOUT_MS);
            QTRY_COMPARE_WITH_TIMEOUT(
                ItemsNamed("artifactsCodeBackground").size(), 2, TIMEOUT_MS);
            NextFrame();
            NextFrame();
            QVERIFY(SaveSnapshot(
                Window(),
                QString::fromLatin1(QTest::currentDataTag()) + "-" + step));
        };
        shot("usual", 1280, 900);
        shot("wide", 1900, 900);
        // The slot of the list is at least its minimum, which grows with the
        // font: the rest is the least of the panel.
        const int least =
            int(std::ceil(SlotByInstance("list")->width() +
                          Panel()->property("minimumWidth").toReal())) +
            1;
        shot("least", least, 900);
        const auto show = [&](const QByteArray& content, const QString& step) {
            static qint64 later = 1000;
            later += 1000;
            QVERIFY(WriteFile(Work("doc.md"), content));
            Publish(Files({Entry(
                Work("doc.md"), QDateTime::currentMSecsSinceEpoch() + later)}));
            QTRY_VERIFY_WITH_TIMEOUT(
                BlockOf(step == "wide-table" ? "far" : "the item after")
                    .isValid(),
                TIMEOUT_MS);
            Window()->resize(1280, 900);
            QTRY_COMPARE_WITH_TIMEOUT(Window()->contentItem()->width(), 1280.0,
                                      TIMEOUT_MS);
            NextFrame();
            NextFrame();
            QVERIFY(SaveSnapshot(
                Window(),
                QString::fromLatin1(QTest::currentDataTag()) + "-" + step));
        };
        show(NEIGHBOURS, "neighbours");
        show(WideTable() +
                 "\n```sh\nnotes backup --dry-run --from /a/very/long/"
                 "path/that/goes/on/and/on --to "
                 "/another/very/long/path/that/goes/"
                 "on\n```\n",
             "wide-table");
        show(PICTURE_TABLE + "\nthe item after\n", "picture-table");
    }

    // The sessions, the chat and Files side by side in a window of 1280.
    void PicturesOfThreePanels_data() {
        QTest::addColumn<bool>("dark");
        QTest::newRow("light") << false;
        QTest::newRow("dark") << true;
    }
    void PicturesOfThreePanels() {
        if (qEnvironmentVariable("ROOST_TEST_SNAPSHOTS").isEmpty()) {
            QSKIP("pictures only");
        }
        QFETCH(bool, dark);
        std::optional<ScopedEnv> themeFile;
        if (dark) {
            QVERIFY(WriteFile(Dir_->filePath("dark-theme.json"), DARK_THEME));
            QVERIFY(WriteFile(Dir_->filePath("config/settings.json"),
                              R"({"theme":"test"})"));
            themeFile.emplace("ROOST_TEST_THEME_FILE",
                              Dir_->filePath("dark-theme.json").toUtf8());
        }
        ShowMarkdown(DOCUMENT);
        if (QTest::currentTestFailed()) {
            return;
        }
        const QJsonObject snapshot{
            {"rev", 1},
            {"items",
             QJsonArray{
                 QJsonObject{{"id", "m1"},
                             {"seq", 1},
                             {"kind", "user"},
                             {"text", "Backups keep failing. Find out why."}},
                 QJsonObject{{"id", "m2"},
                             {"seq", 2},
                             {"kind", "assistant"},
                             {"text",
                              "Nobody starts them. The numbers are in "
                              "`doc.md`.\n\n- one\n- two\n"}}}},
            {"more", false},
            {"status", QJsonObject{{"state", "idle"}}},
            {"runtime", QJsonObject{{"state", "ready"}}}};
        QVERIFY(WriteChatAnswers(
            PluginDir(), {{"open", QJsonObject{{"result", snapshot}}},
                          {"columns", QJsonObject{{"result", QJsonValue()}}}}));
        Layout layout = MakeLayout(false, 260);
        LayoutNode chat;
        chat.Instance = "chat";
        chat.Panel = "chat.view";
        chat.Links.insert(
            "session", {.From = "list", .Output = "selected", .Problem = {}});
        layout.Root.Children.insert(layout.Root.Children.begin() + 1,
                                    std::move(chat));
        layout.Root.Sizes = {LayoutSize::Px(260), LayoutSize::Px(440),
                             LayoutSize::Rest()};
        Window()->resize(1280, 800);
        Shell_->SetLayout(layout);
        QTRY_VERIFY_WITH_TIMEOUT(PanelByInstance("chat") != nullptr &&
                                     Panel() != nullptr &&
                                     Panel()->property("loaded").toBool(),
                                 TIMEOUT_MS);
        if (Panel()->property("selected").isNull()) {
            Choose("doc.md");
        }
        QTRY_COMPARE_WITH_TIMEOUT(ItemsNamed("artifactsCodeBackground").size(),
                                  2, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!ItemsNamed("chatRowText").isEmpty(),
                                 TIMEOUT_MS);
        NextFrame();
        NextFrame();
        QVERIFY(SaveSnapshot(Window(),
                             QString("three-") + QTest::currentDataTag()));
    }

    // Both layouts, with a document and a picture, in ROOST_TEST_SNAPSHOTS.
    void PicturesOfTheWidths_data() { PicturesOfThreePanels_data(); }
    void PicturesOfTheWidths() {
        if (qEnvironmentVariable("ROOST_TEST_SNAPSHOTS").isEmpty()) {
            QSKIP("pictures only");
        }
        QFETCH(bool, dark);
        std::optional<ScopedEnv> themeFile;
        if (dark) {
            QVERIFY(WriteFile(Dir_->filePath("dark-theme.json"), DARK_THEME));
            QVERIFY(WriteFile(Dir_->filePath("config/settings.json"),
                              R"({"theme":"test"})"));
            themeFile.emplace("ROOST_TEST_THEME_FILE",
                              Dir_->filePath("dark-theme.json").toUtf8());
        }
        QVERIFY(SavePicture(Work("chart.png"), 900, 300));
        QVERIFY(WriteFile(Work("backup-report.md"), DOCUMENT));
        QVERIFY(WriteFile(Work("page.html"), "<html></html>"));
        QVERIFY(WriteFile(Work("setup.log"), LOG_TEXT));
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        const QJsonArray entries{Result(Entry(Work("backup-report.md"), now)),
                                 Result(Entry(Work("chart.png"), now - 1000)),
                                 Result(Entry(Work("page.html"), now - 2000)),
                                 Entry(Work("setup.log"), now - 3000)};
        Boot(Files(entries));
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QTRY_COMPARE_WITH_TIMEOUT(Names().size(), 3, TIMEOUT_MS);
        const auto shot = [&](const QString& step) {
            NextFrame();
            NextFrame();
            QVERIFY(SaveSnapshot(
                Window(),
                QString("width-") + QTest::currentDataTag() + "-" + step));
        };
        for (const int width : {400, 600, 900}) {
            ResizePanel(width);
            Choose("backup-report.md");
            QTRY_COMPARE_WITH_TIMEOUT(
                ItemsNamed("artifactsCodeBackground").size(), 2, TIMEOUT_MS);
            shot(QString::number(width) + "-markdown");
            Choose("chart.png");
            QTRY_VERIFY_WITH_TIMEOUT(
                TheImage() != nullptr && TheImage()->implicitWidth() == 900,
                TIMEOUT_MS);
            shot(QString::number(width) + "-image");
        }
        ResizePanel(400);
        Choose("page.html");
        shot("400-external");
        ClickTab("all");
        Query("zzz");
        shot("400-no-match");
        Query("");
        Choose("setup.log");
        ResizePanel(400, Window()->minimumHeight());
        shot("400-low");
        ResizePanel(400);
        Publish(Files({}));
        QTRY_VERIFY_WITH_TIMEOUT(Shown("artifactsEmpty"), TIMEOUT_MS);
        shot("400-empty");
    }

    // Pictures of the panel in ROOST_TEST_SNAPSHOTS, for a person to look at;
    // without it nothing is saved.
    void PicturesOfTheViewers() {
        const QString plan = Dir_->filePath("home/.claude/plans/plan-b.md");
        QVERIFY(WriteFile(plan, MARKDOWN));
        QJsonArray entries = Fixture({"chart.png", "logo.svg", "summary.md",
                                      "build.log", "data.csv", "page.html"});
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        entries.prepend(Entry(plan, now + 1000, true));
        Boot(Files(entries));
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QTRY_COMPARE_WITH_TIMEOUT(Names(), (QStringList{"Plan"}), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Kind(), QString("markdown"), TIMEOUT_MS);
        NextFrame();
        QVERIFY(SaveSnapshot(Window(), "plan"));
        ClickTab("all");
        QTRY_COMPARE_WITH_TIMEOUT(Names().size(), 7, TIMEOUT_MS);
        for (const auto& [name, step] : {std::pair{"chart.png", "image"},
                                         std::pair{"summary.md", "markdown"},
                                         std::pair{"build.log", "text"},
                                         std::pair{"page.html", "external"}}) {
            Choose(name);
            QTRY_COMPARE_WITH_TIMEOUT(Panel()->property("viewNote").toString(),
                                      QString(), TIMEOUT_MS);
            if (QString(step) == "image") {
                QTRY_VERIFY_WITH_TIMEOUT(
                    TheImage() != nullptr && TheImage()->implicitWidth() == 200,
                    TIMEOUT_MS);
            }
            NextFrame();
            QVERIFY(SaveSnapshot(Window(), step));
        }
    }
};

QTEST_MAIN(ArtifactsPanelTest)
#include "artifacts_panel_test.moc"
