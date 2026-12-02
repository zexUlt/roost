// Screenshots of the sessions list with nine groups (the eight colours of the
// categories and "Uncategorized"), one picture per variant of the colour mark
// of a header (issue 410). A tool for the owner's choice, not a check: removed
// together with `SessionsPanel.headerVariant` once a variant is chosen. Needs
// ROOST_TEST_SNAPSHOTS.

#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QQmlExtensionPlugin>
#include <QQuickItem>
#include <QSaveFile>
#include <QTest>

#include "helpers/sessions_window.hpp"
#include "helpers/snapshot.hpp"

using namespace roost::testing;

Q_IMPORT_QML_PLUGIN(Roost_ApiPlugin)
Q_IMPORT_QML_PLUGIN(Roost_ShellPlugin)

class SessionsHeaderShotsTest : public SessionsWindow {
    Q_OBJECT

private:
    // The sessions per group: colours 0..7 in the order of the list, then
    // the sessions without a category.
    static constexpr int GROUP_SIZES[] = {3, 2, 2, 3, 2, 2, 2, 2, 2};
    static constexpr int GROUPS = 9;
    static constexpr int CLOSED[] = {1, 3, 5, 6, 7};

    static QString Id(int n) {
        return QStringLiteral("bg-%1").arg(n, 8, 16, QLatin1Char('0'));
    }

    bool WriteFile(const QString& path, const QJsonDocument& document) {
        QSaveFile file(path);
        return file.open(QIODevice::WriteOnly) &&
               file.write(document.toJson()) >= 0 && file.commit();
    }

private slots:
    void init() { Prepare(); }

    void cleanup() { Teardown(); }

    void Shots() {
        const QStringList names = {"Backend",  "Review",  "Experiments",
                                   "Infra",    "Docs",    "Incidents",
                                   "Research", "Planning"};
        QJsonArray agents;
        QJsonObject categories;
        QJsonObject colors;
        int total = 0;
        for (int group = 0; group < GROUPS; ++group) {
            for (int k = 0; k < GROUP_SIZES[group]; ++k) {
                const int n = ++total;
                const QString id = Id(n);
                agents.append(QJsonObject{
                    {"id", id},
                    {"cwd", QStringLiteral("/work/project-%1").arg(n)},
                    {"kind", "background"},
                    {"startedAt", 1790150000000LL + n * 1000},
                    {"sessionId", QStringLiteral("00000000-0000-4000-8000-%1")
                                      .arg(n, 12, 10, QLatin1Char('0'))},
                    {"name", QStringLiteral("Session %1 of group %2")
                                 .arg(k + 1)
                                 .arg(group + 1)},
                    {"state", n % 4 == 0 ? "working" : "done"}});
                if (group < 8) {
                    categories.insert("claude/" + id, names[group]);
                }
            }
            if (group < 8) {
                colors.insert(names[group], group);
            }
        }
        // Open: groups 1, 3, 5 and the one without a category; pinned: the
        // first one.
        QJsonArray folded;
        for (int group : CLOSED) {
            folded.append(names[group]);
        }
        QVERIFY(QDir().mkpath(Dir_->filePath("config")));
        QVERIFY(WriteFile(
            Dir_->filePath("config/sessions.json"),
            QJsonDocument(QJsonObject{{"version", 1},
                                      {"categories", categories},
                                      {"colors", colors},
                                      {"pinned", QJsonArray{names[0]}},
                                      {"folded", folded}})));
        QVERIFY(WriteFakeClaude(FAKE_CLAUDE));
        QVERIFY(WriteFile(AgentsPath(), QJsonDocument(agents)));
        QVERIFY(StartDaemon());
        OpenWindow();
        if (QTest::currentTestFailed()) {
            return;
        }
        // The sessions of the closed groups are not rows.
        int shown = total;
        for (int group : CLOSED) {
            shown -= GROUP_SIZES[group];
        }
        QTRY_COMPARE_WITH_TIMEOUT(Count(), shown, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!PanelOf(LIST)->property("resetting").toBool(),
                                 TIMEOUT_MS);
        // The default size shows two groups; a tall window shows all nine.
        const QSize defaultSize = Window()->size();
        for (const bool tall : {false, true}) {
            Window()->resize(tall ? QSize(defaultSize.width(), 1150)
                                  : defaultSize);
            QTest::qWait(500);
            for (const char* variant : {"0", "A", "B", "C"}) {
                PanelOf(LIST)->setProperty("headerVariant", variant);
                QTest::qWait(300);
                QVERIFY(SaveSnapshot(Window(), QStringLiteral("%1-%2").arg(
                                                   QString::fromLatin1(variant),
                                                   tall ? "tall" : "default")));
            }
        }
    }
};

QTEST_MAIN(SessionsHeaderShotsTest)
#include "sessions_header_shots_test.moc"
