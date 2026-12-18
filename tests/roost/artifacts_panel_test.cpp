// The panel artifacts.view of the plugin artifacts (plugins/artifacts/qml/
// ArtifactsPanel.qml): the real built plugin and its module RoostArtifacts, the
// real window with the sessions list beside the panel (the panel's `session`
// is linked to the list), the real roostd. The agent is `fixchat`, whose
// backend is tests/helpers/fixture_backend: it answers fixchat.files.open from
// files.json and records the calls in files.calls; the event
// fixchat.files.<session>.changed is published through its command
// fixture.notify. The payload is what the backend of Claude sends
// (plugins/claude/backend/files_sessions.cpp, ToJson): {files: [{path, mtime
// in ms, size, kind: "plan" only for a plan}]}. The files are in a temporary
// directory, which is the cwd of the sessions. Every warning fails a case.

#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFontMetricsF>
#include <QImage>
#include <QJsonArray>
#include <QJsonObject>
#include <QQmlExtensionPlugin>
#include <QQmlIncubator>
#include <QQmlProperty>
#include <QQuickItem>
#include <QQuickWindow>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

#include <memory>
#include <optional>

#include "helpers/chat_fixture.hpp"
#include "helpers/layout_window.hpp"
#include "helpers/scoped_env.hpp"
#include "helpers/snapshot.hpp"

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

const QByteArray LOG_TEXT =
    "2025-10-09T12:00:00 start\n2025-10-09T12:00:01 step one done\n"
    "2025-10-09T12:00:02 finished\n";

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
    }
    if (!jobPath.isEmpty()) {
        entry.insert("kind", "job");
        entry.insert("jobPath", jobPath);
    }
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
    QString Work(const QString& name = {}) const {
        return QDir(Dir_->filePath("work")).filePath(name);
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
        layout.Root.Sizes = {LayoutSize::Px(240), LayoutSize::Rest()};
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
        Shell_->SetLayout(layout);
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
            if (Panel()->isAncestorOf(item)) {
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

    // Selects the row with this name, as a click does.
    void Choose(const QString& name) {
        const QVariantList files = Panel()->property("files").toList();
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

private slots:
    void init() {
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
    // folder is shown as `job`, `job/tmp` for a subfolder, not as that path.
    void AJobFileShowsTheShortJobFolder() {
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
        Open();
        QTRY_COMPARE_WITH_TIMEOUT(Panel()->property("files").toList().size(), 2,
                                  TIMEOUT_MS);
        const QStringList details = Rows("artifactsDetail");
        QCOMPARE(details.size(), 2);
        QVERIFY2(details.at(0).startsWith("job · "), qPrintable(details.at(0)));
        QVERIFY2(details.at(1).startsWith("job/tmp · "),
                 qPrintable(details.at(1)));
        QVERIFY(SaveSnapshot(Window(), "job"));
    }

    // The newest file is first, with its folder relative to the cwd; the plan
    // has the badge, the others do not.
    void TheListIsNewestFirstAndAPlanHasABadge() {
        const QJsonArray entries = Fixture({"old.png", "notes.md", "run.log"});
        QVERIFY(WriteFile(Work("sub/dir/report.txt"), LOG_TEXT));
        QJsonArray list = entries;
        // The newest: the plan, outside the order of the backend's array.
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
        Open();
        QTRY_COMPARE_WITH_TIMEOUT(Panel()->property("files").toList().size(), 5,
                                  TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(
            Names(),
            (QStringList{"plan-1.md", "report.txt", "old.png", "notes.md",
                         "run.log"}),
            TIMEOUT_MS);
        // Folders relative to the cwd; the time of day or a date.
        const QStringList details = Rows("artifactsDetail");
        QCOMPARE(details.size(), 5);
        QVERIFY2(details.at(0).startsWith("~/.claude/plans · "),
                 qPrintable(details.at(0)));
        QVERIFY2(details.at(1).startsWith("sub/dir · "),
                 qPrintable(details.at(1)));
        // A file in the cwd shows only the time.
        QVERIFY2(
            !details.at(2).contains(" · ") && !details.at(2).startsWith("."),
            qPrintable(details.at(2)));
        // One badge, in the row of the plan.
        QList<QQuickItem*> badges;
        for (QQuickItem* badge : ItemsNamed("artifactsPlanBadge")) {
            if (badge->isVisible()) {
                badges.append(badge);
            }
        }
        QCOMPARE(badges.size(), 1);
        QQuickItem* planRow = badges.first()->parentItem();
        while (planRow != nullptr && planRow->objectName() != "artifactsRow") {
            planRow = planRow->parentItem();
        }
        QVERIFY(planRow != nullptr);
        QCOMPARE(planRow->findChild<QQuickItem*>("artifactsName")
                     ->property("text")
                     .toString(),
                 QString("plan-1.md"));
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
        Open();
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
        QCOMPARE(In("artifactsMarkdown")->property("textFormat").toInt(),
                 static_cast<int>(Qt::MarkdownText));
        QTRY_COMPARE_WITH_TIMEOUT(
            In("artifactsMarkdown")->property("text").toString(),
            QString::fromUtf8(MARKDOWN), TIMEOUT_MS);
        // A file with no view offers the default app.
        Choose("k.pdf");
        QTRY_VERIFY_WITH_TIMEOUT(Shown("artifactsOpen"), TIMEOUT_MS);
        QVERIFY(!In("artifactsFit")->isVisible());
    }

    // The header of the layout (PanelHeader.qml) is over the panel and has the
    // close: the buttons of the viewer's head lie under it.
    void TheViewerHeadIsUnderTheHeaderOfTheLayout() {
        Boot(Files(Fixture({"page.html"})));
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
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
        Open();
        QTRY_COMPARE_WITH_TIMEOUT(Names().size(), 2, TIMEOUT_MS);
        UrlSink sink;
        const QString first = QFileInfo(Work("page.html")).canonicalFilePath();
        const QString folder = QFileInfo(Work()).canonicalFilePath();
        QTRY_VERIFY_WITH_TIMEOUT(Shown("artifactsOpen"), TIMEOUT_MS);
        const auto click = [&](const char* name) {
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
        Open();
        QTRY_COMPARE_WITH_TIMEOUT(Names().size(), 1, TIMEOUT_MS);
        const auto resolve = [&](const QString& link) {
            QVariant url;
            QMetaObject::invokeMethod(Panel(), "linkUrl",
                                      Q_RETURN_ARG(QVariant, url),
                                      Q_ARG(QVariant, link));
            return url.toString();
        };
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
        Open();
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
        Open();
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
        Open();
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

    // The cwd comes (or changes) after the list: the folders are shown again
    // from the list as it was sent, with the plan badge.
    void ThePlanBadgeSurvivesARefreshOfTheCwd() {
        const QString plan = Dir_->filePath("home/.claude/plans/plan-2.md");
        QVERIFY(WriteFile(plan, MARKDOWN));
        QVERIFY(WriteFile(Work("sub/note.txt"), LOG_TEXT));
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        Boot(Files(
            {Entry(plan, now, true), Entry(Work("sub/note.txt"), now - 1)}));
        if (QTest::currentTestFailed()) {
            return;
        }
        Open();
        QTRY_COMPARE_WITH_TIMEOUT(Names().size(), 2, TIMEOUT_MS);
        const auto badges = [&] {
            int count = 0;
            for (QQuickItem* badge : ItemsNamed("artifactsPlanBadge")) {
                count += badge->isVisible() && Panel()->isAncestorOf(badge);
            }
            return count;
        };
        QTRY_COMPARE_WITH_TIMEOUT(badges(), 1, TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Rows("artifactsDetail").at(1).left(6),
                                  QString("sub · "), TIMEOUT_MS);
        // Another cwd, then the real one again: refreshCwd shows the list anew.
        Panel()->setProperty("cwd", "/elsewhere");
        QMetaObject::invokeMethod(Panel(), "refreshCwd");
        QTRY_COMPARE_WITH_TIMEOUT(Rows("artifactsDetail").at(1).left(6),
                                  QString("sub · "), TIMEOUT_MS);
        QCOMPARE(badges(), 1);
        QVERIFY(Panel()
                    ->property("files")
                    .toList()
                    .at(0)
                    .toMap()
                    .value("plan")
                    .toBool());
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
        Open(TWO);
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
        QTRY_COMPARE_WITH_TIMEOUT(Names().size(), 7, TIMEOUT_MS);
        for (const auto& [name, step] :
             {std::pair{"plan-b.md", "plan"}, std::pair{"chart.png", "image"},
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
