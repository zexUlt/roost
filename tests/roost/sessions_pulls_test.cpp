// The pull request of a session's branch in the window (the plugin `pulls`):
// the mark in the row of the sessions list and in the head of the terminal, and
// what a click and the command pulls.open do. The real roostd with the real
// plugin, a real git repository as the directory of a session and a fake `gh`
// first in the PATH of the daemon (never the real one); the window is
// helpers/sessions_window.hpp. A web address is not opened: the test takes the
// handler of the scheme https.

#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QQmlExtensionPlugin>
#include <QQuickItem>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <QUrl>

#include <memory>

#include "helpers/scoped_env.hpp"
#include "helpers/sessions_window.hpp"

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

const QString PULL_URL = QStringLiteral("https://github.com/o/r/pull/12");

}  // namespace

class SessionsPullsTest : public SessionsWindow {
    Q_OBJECT

private:
    // A git repository on `feature` with one commit; its path as git says it.
    QString MakeRepo() {
        const QString dir = Work_->filePath("repo");
        if (!QDir().mkpath(dir)) {
            return {};
        }
        const QString git = QStandardPaths::findExecutable("git");
        for (const QStringList& arguments :
             {QStringList{"init", "-q"},
              QStringList{"checkout", "-q", "-b", "feature"},
              QStringList{"-c", "user.name=t", "-c", "user.email=t@t", "commit",
                          "-q", "--allow-empty", "-m", "x"}}) {
            QProcess process;
            process.setWorkingDirectory(dir);
            process.start(git, arguments);
            if (!process.waitForFinished(TIMEOUT_MS) ||
                process.exitCode() != 0) {
                return {};
            }
        }
        return QFileInfo(dir).canonicalFilePath();
    }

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

    // The first session of the fixture works in the repository, whose branch
    // has a pull request with a failed check; the daemon starts with the fake
    // gh first in its PATH.
    bool Prepare12() {
        const QString repo = MakeRepo();
        if (repo.isEmpty()) {
            return false;
        }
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
        if (!QDir().mkpath(Work_->filePath("gh")) ||
            !WriteFile(Work_->filePath("gh/pr.feature.json"),
                       QJsonDocument(pull).toJson())) {
            return false;
        }
        QJsonArray rows =
            QJsonDocument::fromJson(
                ReadFile(QStringLiteral(FIXTURES_DIR "/claude_agents.json")))
                .array();
        QJsonObject first = rows.at(0).toObject();
        first.insert("cwd", repo);
        rows.replace(0, first);
        return WriteFile(AgentsPath(),
                         QJsonDocument(rows).toJson(QJsonDocument::Compact));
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

    QQuickItem* HeadMark() {
        return PanelOf(TERMINAL)->findChild<QQuickItem*>("terminalPull");
    }

    void Click(QQuickItem* item) {
        QTest::mouseClick(
            Window(), Qt::LeftButton, Qt::NoModifier,
            item->mapToScene(QPointF(item->width() / 2, item->height() / 2))
                .toPoint());
    }

    // The command as the palette runs it.
    void RunOpenCommand() {
        const QFuture<rpc::Result> ran =
            Api_->Commands().RunByPerson(QStringLiteral("pulls.open"));
        QTRY_VERIFY_WITH_TIMEOUT(ran.isFinished(), TIMEOUT_MS);
    }

    std::unique_ptr<QTemporaryDir> Work_;
    std::unique_ptr<ScopedEnv> GhDir_;
    std::unique_ptr<UrlSink> Sink_;

private slots:
    void init() {
        Prepare();
        Work_ = std::make_unique<QTemporaryDir>();
        QVERIFY(Work_->isValid());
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

    void TheRowOfASessionWithAPullRequestShowsItAndAClickOpensIt() {
        Boot(4, FAKE_CLAUDE, false, [this] { return Prepare12(); });
        QQuickItem* mark = Mark(ALPHA);
        QVERIFY(mark != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(mark->isVisible(), TIMEOUT_MS);
        QCOMPARE(mark->property("text").toString(), "#12 failing");
        // Sessions in no git directory have none.
        for (const QString& id : {BETA, GAMMA, DELTA}) {
            QQuickItem* other = Mark(id);
            QVERIFY(other != nullptr);
            QVERIFY(!other->isVisible());
        }

        Click(mark);
        QTRY_COMPARE_WITH_TIMEOUT(Sink_->Urls, QStringList{PULL_URL},
                                  TIMEOUT_MS);
    }

    void TheHeadOfTheTerminalShowsItAndTheCommandOpensIt() {
        Boot(4, FAKE_CLAUDE, false, [this] { return Prepare12(); });
        QQuickItem* mark = Mark(ALPHA);
        QVERIFY(mark != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(mark->isVisible(), TIMEOUT_MS);

        // The session is open: its head has the mark.
        TapRow(static_cast<int>(Ids().indexOf(ALPHA)));
        QTRY_VERIFY_WITH_TIMEOUT(
            HeadMark() != nullptr && HeadMark()->isVisible(), TIMEOUT_MS);
        QCOMPARE(HeadMark()->property("text").toString(), "#12 failing");
        RunOpenCommand();
        QTRY_COMPARE_WITH_TIMEOUT(Sink_->Urls, QStringList{PULL_URL},
                                  TIMEOUT_MS);

        // The click on the mark of the head does the same.
        Click(HeadMark());
        QTRY_COMPARE_WITH_TIMEOUT(
            Sink_->Urls, (QStringList{PULL_URL, PULL_URL}), TIMEOUT_MS);

        // A session without one: no mark, and the command opens nothing (it
        // has run when its answer is in).
        TapRow(static_cast<int>(Ids().indexOf(BETA)));
        QTRY_VERIFY_WITH_TIMEOUT(!HeadMark()->isVisible(), TIMEOUT_MS);
        RunOpenCommand();
        QCOMPARE(Sink_->Urls.size(), 2);
    }
};

QTEST_MAIN(SessionsPullsTest)
#include "sessions_pulls_test.moc"
