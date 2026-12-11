// A shell of the window's connection in a TerminalItem, on the real roostd: the
// window API spawns it (`shell.spawn`), the item shows `{agent: "shell", id}`,
// takes the input, and ends when `shell.kill` is called.

#include <QJsonArray>
#include <QJsonObject>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQmlExtensionPlugin>
#include <QQuickItem>
#include <QQuickWindow>
#include <QSignalSpy>
#include <QTest>

#include <memory>

#include "api/api.hpp"
#include "helpers/roostd_process.hpp"
#include "qml_api/roost_singleton.hpp"
#include "qml_api/terminal_item.hpp"
#include "terminal/renderer.hpp"
#include "terminal/session_pane.hpp"

using namespace roost;
using roost::testing::RoostdProcess;

// The static plugin of module Roost.Api, linked into this executable.
Q_IMPORT_QML_PLUGIN(Roost_ApiPlugin)

namespace {

constexpr int TIMEOUT_MS = 10000;
constexpr int COLUMNS = 80;
constexpr int ROWS = 24;

const char* const QML = R"(
import QtQuick
import Roost.Api

Item {
    property var ref: null
    TerminalItem {
        objectName: "terminal"
        anchors.fill: parent
        session: parent.ref
    }
}
)";

QString Screen(const std::shared_ptr<TerminalSession>& session) {
    if (!session) {
        return {};
    }
    const auto lock = session->Lock();
    return QString::fromUtf8(session->Dump(lock).value_or("dump failed"));
}

}  // namespace

class TerminalItemShellTest : public QObject {
    Q_OBJECT

private:
    // The answer of a call of the window API, once it has come.
    rpc::Result Call(const QString& method, const QJsonValue& params) {
        QFuture<rpc::Result> future =
            Api_->Dispatch().Call(method, params, this);
        const bool done =
            QTest::qWaitFor([&] { return future.isFinished(); }, TIMEOUT_MS);
        return done ? future.result()
                    : std::unexpected(rpc::Error{.Message = "timed out"});
    }

private slots:
    void AShellSpawnedByTheWindowApiRunsInATerminalItemUntilKilled() {
        RoostdProcess daemon;
        QVERIFY(daemon.IsValid());
        QVERIFY(daemon.Start(ROOSTD_PATH));
        QQmlEngine engine;
        auto* const singleton =
            engine.singletonInstance<RoostSingleton*>("Roost.Api", "Roost");
        QVERIFY(singleton != nullptr);
        Api_ = std::make_unique<api::Api>();
        singleton->setApi(*Api_);
        QSignalSpy connected(Api_.get(), &api::Api::Connected);
        Api_->Connect(daemon.SocketPath());
        QVERIFY(!connected.isEmpty() || Api_->IsConnected() ||
                connected.wait(TIMEOUT_MS));

        QQuickWindow window;
        QQmlComponent component(&engine);
        component.setData(QML, QUrl());
        std::unique_ptr<QQuickItem> page(
            qobject_cast<QQuickItem*>(component.create()));
        QVERIFY2(page, qPrintable(component.errorString()));
        auto* const item = page->findChild<TerminalItem*>("terminal");
        QVERIFY(item != nullptr);
        page->setParentItem(window.contentItem());
        const CellMetrics cell = MeasureCell(item->font());
        window.resize(COLUMNS * cell.Width, ROWS * cell.Height);
        page->setSize(QSizeF(window.size()));
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));

        const rpc::Result spawned = Call(
            "shell.spawn", QJsonObject{{"command", QJsonArray{"/bin/sh"}}});
        QVERIFY(spawned.has_value());
        const QString id = spawned->toObject().value("id").toString();
        QVERIFY(!id.isEmpty());
        const rpc::Result listed = Call("shells.list", QJsonValue());
        QVERIFY(listed.has_value());
        QCOMPARE(listed->toObject().value("shells").toArray().size(), 1);

        page->setProperty("ref", QVariantMap{{"agent", "shell"}, {"id", id}});
        QTRY_COMPARE_WITH_TIMEOUT(item->status(), QStringLiteral("open"),
                                  TIMEOUT_MS);
        item->sendText(QStringLiteral("echo $((20+22))\r"));
        auto* const pane = item->findChild<SessionPane*>();
        QVERIFY(pane != nullptr);
        // 42 is only in the output: the typed line has the sum.
        QTRY_VERIFY_WITH_TIMEOUT(Screen(pane->Session()).contains("\r\n42"),
                                 TIMEOUT_MS);

        QVERIFY(Call("shell.kill", QJsonObject{{"id", id}}).has_value());
        QTRY_COMPARE_WITH_TIMEOUT(item->status(), QStringLiteral("ended"),
                                  TIMEOUT_MS);
        const rpc::Result left = Call("shells.list", QJsonValue());
        QVERIFY(left.has_value());
        QVERIFY(left->toObject().value("shells").toArray().isEmpty());

        page->setParentItem(nullptr);
        page.reset();
        Api_.reset();
    }

private:
    std::unique_ptr<api::Api> Api_;
};

QTEST_MAIN(TerminalItemShellTest)
#include "terminal_item_shell_test.moc"
