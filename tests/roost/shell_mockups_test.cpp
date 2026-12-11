// Throwaway: pictures of a future shell panel (mockups), not committed.

#include <QImage>
#include <QPainter>
#include <QQuickItemGrabResult>
#include <QSaveFile>
#include <QSignalSpy>
#include <QTest>
#include <optional>

#include "helpers/layout_window.hpp"
#include "helpers/scoped_env.hpp"
#include "helpers/snapshot.hpp"

using namespace roost;
using namespace roost::testing;

class ShellMockupsTest : public LayoutWindow {
    Q_OBJECT

private:
    std::optional<ScopedEnv> Home_;
    std::optional<ScopedEnv> Socket_;
    std::optional<ScopedEnv> Config_;

    static int Writes(const QSignalSpy& spy) {
        int count = 0;
        for (const auto& call : spy) {
            if (call.at(0).toString() == QLatin1String("layout")) {
                ++count;
            }
        }
        return count;
    }

    void ClickInMenu(const QString& instance, const char* item) {
        QQuickItem* slot = nullptr;
        const auto placed = [&] {
            slot = SlotByInstance(instance);
            return slot != nullptr && slot->isVisible() && slot->width() > 0 &&
                   slot->height() > 0;
        };
        QTRY_VERIFY_WITH_TIMEOUT(placed(), TIMEOUT_MS);
        QTest::mouseClick(
            Window(), Qt::RightButton, Qt::NoModifier,
            slot->mapToScene(QPointF(slot->width() / 2, slot->height() / 2))
                .toPoint());
        QObject* popup = Root()->findChild<QObject*>("panelMenu");
        QVERIFY(popup != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(popup->property("visible").toBool() &&
                                     popup->property("instance") == instance,
                                 TIMEOUT_MS);
        QQuickItem* entry = Root()->findChild<QQuickItem*>(item);
        QVERIFY(entry != nullptr);
        QSignalSpy spy(&Api_->Store(), &api::StoreService::Changed);
        QTest::mouseClick(
            Window(), Qt::LeftButton, Qt::NoModifier,
            entry->mapToScene(QPointF(entry->width() / 2, entry->height() / 2))
                .toPoint());
        QTRY_COMPARE_WITH_TIMEOUT(Writes(spy), 1, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!popup->property("visible").toBool(),
                                 TIMEOUT_MS);
    }

    void Shot(const QString& step) {
        // A few frames for the layout and the fonts to settle.
        QTest::qWait(500);
        QVERIFY(SaveSnapshot(Window(), step));
    }

    // Throwaway: a picture of the window under the exact name, no waiting for
    // a state (a mockup, not a test).
    QImage Grab() {
        QTest::qWait(500);
        QSignalSpy swapped(Window(), &QQuickWindow::frameSwapped);
        Window()->update();
        (void)swapped.wait(10000);
        auto result = Window()->contentItem()->grabToImage();
        bool ready = false;
        QObject::connect(result.data(), &QQuickItemGrabResult::ready,
                         [&ready] { ready = true; });
        (void)QTest::qWaitFor([&ready] { return ready; }, 10000);
        return result->image();
    }

    void Save(const QImage& image, const QString& name) {
        const QString dir = qEnvironmentVariable("ROOST_TEST_SNAPSHOTS");
        QDir().mkpath(dir);
        QVERIFY(image.save(QDir(dir).filePath(name)));
    }

    void SetShell(const QString& state) {
        Root()
            ->findChild<QObject*>("statusBar")
            ->setProperty("mockShell", state);
    }

    static LayoutNode Leaf(const QString& instance, const QString& panel,
                           const QString& list = {}) {
        LayoutNode node;
        node.Instance = instance;
        node.Panel = panel;
        if (!list.isEmpty()) {
            node.Links.insert(
                "session", {.From = list, .Output = "selected", .Problem = {}});
        }
        return node;
    }

    static LayoutNode Split(bool horizontal, std::vector<LayoutNode> children,
                            std::vector<LayoutSize> sizes) {
        LayoutNode node;
        node.Kind = ELayoutNodeKind::Split;
        node.Horizontal = horizontal;
        node.Children = std::move(children);
        node.Sizes = std::move(sizes);
        return node;
    }

    // list | (chat | agent terminal) over shell, or without the shell.
    void SeedChatLayout(bool withShell) {
        LayoutNode top = Split(
            true, {Leaf("chat", TERMINAL), Leaf("agent", TERMINAL, "list")},
            {LayoutSize::Rest(), LayoutSize::Px(440)});
        LayoutNode right =
            withShell ? Split(false, {std::move(top), Leaf("shell", TERMINAL)},
                              {LayoutSize::Rest(), LayoutSize::Px(190)})
                      : std::move(top);
        Layout layout;
        layout.Root = Split(true, {Leaf("list", LIST), std::move(right)},
                            {LayoutSize::Px(260), LayoutSize::Rest()});
        QVERIFY(QDir().mkpath(Dir_->filePath("config")));
        QSaveFile file(Dir_->filePath("config/layout.json"));
        QVERIFY(file.open(QIODevice::WriteOnly));
        QVERIFY(file.write(QJsonDocument(LayoutToJson(layout)).toJson()) > 0);
        QVERIFY(file.commit());
    }

    void BootChat(bool withShell) {
        SeedChatLayout(withShell);
        if (QTest::currentTestFailed()) {
            return;
        }
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        Window()->resize(1200, 760);
        WaitForLayout({{"list", "agent"}}, false);
        OpenIn("list", "agent", 0);
        if (QTest::currentTestFailed()) {
            return;
        }
        PanelByInstance("chat")->setProperty("mockState", "chat");
        if (withShell) {
            PanelByInstance("shell")->setProperty("mockState", "dock");
        }
    }

private slots:
    void init() {
        Prepare();
        QVERIFY(QDir().mkpath(Dir_->filePath("home")));
        Home_.emplace("HOME", Dir_->filePath("home").toUtf8());
        Socket_.emplace("ROOST_SOCKET", SocketPath().toUtf8());
        Config_.emplace("ROOST_CONFIG", Dir_->filePath("config").toUtf8());
    }

    void cleanup() {
        Teardown();
        Config_.reset();
        Socket_.reset();
        Home_.reset();
    }

    void Mockups() {
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        Window()->resize(1200, 760);
        WaitForLayout({{"list", "terminal"}});
        OpenIn("list", "terminal", 0);
        if (QTest::currentTestFailed()) {
            return;
        }
        QQuickItem* shell = PanelByInstance("terminal");
        SetShell("open");
        shell->setProperty("mockState", "working");
        Shot("working");
        shell->setProperty("mockState", "exited");
        Shot("exited");
        shell->setProperty("mockState", "confirm");
        Shot("confirm-close");
        QObject* dialog = shell->findChild<QObject*>("confirmDialog");
        QVERIFY(dialog != nullptr);
        QMetaObject::invokeMethod(dialog, "close");
        QTRY_VERIFY_WITH_TIMEOUT(!dialog->property("visible").toBool(),
                                 TIMEOUT_MS);
        shell->setProperty("mockState", "");
        // The agent terminal into tabs with a second one: the tab shot.
        ClickInMenu("terminal", "menuSplitRight");
        QTRY_VERIFY_WITH_TIMEOUT(SlotByInstance("terminal-2") != nullptr &&
                                     SlotByInstance("terminal-2")->isVisible(),
                                 TIMEOUT_MS);
        ClickInMenu("terminal-2", "menuIntoTabs");
        QTRY_VERIFY_WITH_TIMEOUT(PanelByInstance("terminal-2") != nullptr &&
                                     SlotByInstance("terminal-2")->isVisible(),
                                 TIMEOUT_MS);
        PanelByInstance("terminal-2")->setProperty("mockState", "tabbed");
        Shot("tab");
    }

    void WithChat() {
        BootChat(true);
        if (QTest::currentTestFailed()) {
            return;
        }
        SetShell("open");
        Save(Grab(), "with-chat.png");
    }

    void Collapsed() {
        BootChat(false);
        if (QTest::currentTestFailed()) {
            return;
        }
        SetShell("hiddenNew");
        Save(Grab(), "collapsed.png");
        // The bar, three states stacked: the right 500 px, 2x.
        QImage sheet(1000, 4 * 64 + 3 * 8, QImage::Format_ARGB32);
        sheet.fill(Qt::white);
        QPainter painter(&sheet);
        int row = 0;
        for (const char* state : {"none", "hidden", "hiddenNew", "open"}) {
            SetShell(state);
            const QImage full = Grab();
            const int barHeight = static_cast<int>(
                Root()->findChild<QQuickItem*>("statusBar")->height());
            const QImage crop =
                full.copy(full.width() - 500, full.height() - barHeight, 500,
                          barHeight)
                    .scaled(1000, 2 * barHeight, Qt::IgnoreAspectRatio,
                            Qt::SmoothTransformation);
            painter.drawImage(0, row * 68, crop);
            ++row;
        }
        painter.end();
        Save(sheet, "statusbar.png");
    }
};

QTEST_MAIN(ShellMockupsTest)
#include "shell_mockups_test.moc"
