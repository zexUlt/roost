// Option as Alt (settings.macosOptionAsAlt, SettingsWindow.qml, Theme): the box
// on the Appearance page writes the key, the theme of every window follows it
// (Roost.theme.terminalOptionAsAlt, which the terminals bind), a value that is
// not a mode is a problem and shows Left Option, and the reset button removes
// the key. A settings window against one real roostd; ROOST_CONFIG is the
// directory of roostd's own temporary tree, so the settings of the user are
// never read.

#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQmlExtensionPlugin>
#include <QQuickItem>
#include <QQuickItemGrabResult>
#include <QQuickWindow>
#include <QSignalSpy>
#include <QTest>

#include <memory>

#include "api/api.hpp"
#include "api/api_test_support.hpp"
#include "helpers/roostd_process.hpp"
#include "helpers/scoped_env.hpp"
#include "qml_api/roost_singleton.hpp"
#include "qml_api/theme.hpp"
#include "roost/controls_style.hpp"
#include "roost/plugin_loader.hpp"

using namespace roost;
using namespace roost::api_test;

Q_IMPORT_QML_PLUGIN(Roost_ApiPlugin)
Q_IMPORT_QML_PLUGIN(Roost_ShellPlugin)

namespace {

// The entries of the box, in order.
constexpr int OFF = 0;
constexpr int LEFT = 1;
constexpr int RIGHT = 2;
constexpr int BOTH = 3;

QQuickItem* FindItem(QQuickItem* root, const QString& name) {
    if (root->objectName() == name) {
        return root;
    }
    for (QQuickItem* child : root->childItems()) {
        if (QQuickItem* found = FindItem(child, name)) {
            return found;
        }
    }
    return nullptr;
}

}  // namespace

// One window of roost: its own Api, engine, loader and the settings window.
struct OptionWindow {
    std::unique_ptr<api::Api> Api = std::make_unique<api::Api>();
    std::unique_ptr<QQmlEngine> Engine = std::make_unique<QQmlEngine>();
    RoostSingleton* Singleton = nullptr;
    roost::sdk_host::NativePlugins Natives{*Api};
    std::unique_ptr<PluginLoader> Loader;
    std::unique_ptr<QObject> Object;
    std::unique_ptr<QSignalSpy> Read;

    ~OptionWindow() {
        Read.reset();
        Object.reset();
        Loader.reset();
        Engine.reset();
        Api.reset();
    }

    QQuickWindow* Window() const {
        return qobject_cast<QQuickWindow*>(Object.get());
    }

    QQuickItem* Find(const QString& name) const {
        return FindItem(Window()->contentItem(), name);
    }

    QString Mode() const { return Singleton->theme()->terminalOptionAsAlt(); }

    int BoxIndex() const {
        return Find("optionAsAltBox")->property("currentIndex").toInt();
    }

    QStringList Problems() const {
        QStringList texts;
        for (const QVariant& problem : Singleton->theme()->settingsProblems()) {
            texts.append(problem.toMap().value("text").toString());
        }
        return texts;
    }

    // What the user does to the box: chooses an entry of the list.
    bool Choose(int index) const {
        QQuickItem* box = Find("optionAsAltBox");
        return box != nullptr &&
               QMetaObject::invokeMethod(box, "activated", Q_ARG(int, index));
    }

    bool Reset() const {
        QQuickItem* button = Find("optionAsAltReset");
        return button != nullptr &&
               QMetaObject::invokeMethod(button, "clicked");
    }

    // Saves a picture of the row of the setting as <case>-<step>.png when
    // ROOST_TEST_SNAPSHOTS names a directory, for a person to look at.
    void Snapshot(const QString& step) {
        const QString directory = qEnvironmentVariable("ROOST_TEST_SNAPSHOTS");
        if (directory.isEmpty()) {
            return;
        }
        QVERIFY(QDir().mkpath(directory));
        const QString name =
            QStringLiteral("%1-%2.png")
                .arg(QString::fromLatin1(QTest::currentTestFunction()), step);
        QSharedPointer<QQuickItemGrabResult> result =
            Find("optionAsAltRow")->grabToImage();
        QVERIFY(!result.isNull());
        QSignalSpy ready(result.data(), &QQuickItemGrabResult::ready);
        QVERIFY(ready.wait(TIMEOUT_MS) || !ready.isEmpty());
        QVERIFY(result->saveToFile(QDir(directory).filePath(name)));
    }
};

class OptionAsAltSettingsTest : public QObject {
    Q_OBJECT

private:
    std::unique_ptr<OptionWindow> OpenReadWindow() {
        auto window = std::make_unique<OptionWindow>();
        QSignalSpy connected(window->Api.get(), &api::Api::Connected);
        window->Singleton = window->Engine->singletonInstance<RoostSingleton*>(
            "Roost.Api", "Roost");
        if (window->Singleton == nullptr) {
            return nullptr;
        }
        window->Singleton->setApi(*window->Api);
        window->Api->Connect(Daemon_->SocketPath());
        if (connected.isEmpty() && !connected.wait(TIMEOUT_MS)) {
            return nullptr;
        }
        if (!QTest::qWaitFor([&] { return window->Api->Plugins().IsLoaded(); },
                             TIMEOUT_MS)) {
            return nullptr;
        }
        window->Loader = std::make_unique<PluginLoader>(
            *window->Engine, window->Api->Plugins(), *window->Singleton,
            window->Natives);
        QQmlComponent component(window->Engine.get(), "Roost.Shell",
                                "SettingsWindow");
        window->Object.reset(component.create());
        if (window->Object == nullptr || window->Window() == nullptr) {
            qWarning("%s", qPrintable(component.errorString()));
            return nullptr;
        }
        window->Object->setProperty("opensFiles", false);
        window->Read = std::make_unique<QSignalSpy>(
            window->Object.get(), SIGNAL(settingsDocumentChanged()));
        if (!window->Read->isValid()) {
            return nullptr;
        }
        // Option as Alt is on the Keys page.
        const QVariantMap keysPage{{"category", "keys"}};
        QMetaObject::invokeMethod(window->Object.get(), "open",
                                  Q_ARG(QVariant, keysPage));
        return QTest::qWaitFor([&] { return !window->Read->isEmpty(); },
                               TIMEOUT_MS)
                   ? std::move(window)
                   : nullptr;
    }

    QJsonObject Settings() const {
        QFile file(Daemon_->ConfigPath() + "/settings.json");
        if (!file.open(QIODevice::ReadOnly)) {
            return {};
        }
        return QJsonDocument::fromJson(file.readAll()).object();
    }

    bool WriteSettings(const QJsonObject& settings) {
        QFile file(Daemon_->ConfigPath() + "/settings.json");
        return QDir().mkpath(Daemon_->ConfigPath()) &&
               file.open(QIODevice::WriteOnly | QIODevice::Truncate) &&
               file.write(QJsonDocument(settings).toJson()) > 0;
    }

    std::unique_ptr<testing::RoostdProcess> Daemon_;
    std::unique_ptr<testing::ScopedEnv> Config_;

private slots:
    void initTestCase() { roost::SelectControlsStyle(); }

    void init() {
        Daemon_ = std::make_unique<testing::RoostdProcess>();
        QVERIFY(Daemon_->IsValid());
        Config_ = std::make_unique<testing::ScopedEnv>(
            "ROOST_CONFIG", Daemon_->ConfigPath().toUtf8());
    }

    void cleanup() {
        Daemon_.reset();
        Config_.reset();
    }

    // Without the key the left Option key is Alt and the right one is not.
    void WithoutTheKeyTheLeftOptionKeyIsAlt() {
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        auto window = OpenReadWindow();
        QVERIFY(window);
        QCOMPARE(window->Mode(), QString("left"));
        QCOMPARE(window->BoxIndex(), LEFT);
        QVERIFY(!window->Find("optionAsAltReset")->isVisible());
        QVERIFY(window->Problems().isEmpty());
#ifdef Q_OS_MACOS
        QVERIFY(window->Find("optionAsAltRow")->isVisible());
#endif
        // The row is on the Keys page, not on Appearance.
        QVERIFY(window->Find("keysPage")
                    ->isAncestorOf(window->Find("optionAsAltRow")));
        QVERIFY(!window->Find("appearancePage")
                     ->isAncestorOf(window->Find("optionAsAltRow")));
        window->Snapshot("left");
    }

    // A choice is in settings.json and in the theme of every window.
    void TheChoiceIsWrittenAndEveryWindowFollows() {
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        auto first = OpenReadWindow();
        auto second = OpenReadWindow();
        QVERIFY(first);
        QVERIFY(second);

        const QStringList names{"off", "left", "right", "both"};
        for (const int index : {BOTH, RIGHT, OFF}) {
            QVERIFY(first->Choose(index));
            QTRY_COMPARE_WITH_TIMEOUT(first->Mode(), names[index], TIMEOUT_MS);
            QTRY_COMPARE_WITH_TIMEOUT(second->Mode(), names[index], TIMEOUT_MS);
            QTRY_COMPARE_WITH_TIMEOUT(
                Settings().value("macosOptionAsAlt").toString(), names[index],
                TIMEOUT_MS);
            QTRY_COMPARE_WITH_TIMEOUT(second->BoxIndex(), index, TIMEOUT_MS);
        }
#ifdef Q_OS_MACOS
        QTRY_VERIFY_WITH_TIMEOUT(first->Find("optionAsAltReset")->isVisible(),
                                 TIMEOUT_MS);
        first->Snapshot("off");
#else
        // The row is macOS only: the key is written, the row stays hidden.
        QVERIFY(!first->Find("optionAsAltRow")->isVisible());
        QVERIFY(!first->Find("optionAsAltReset")->isVisible());
#endif
    }

    // The reset button removes the key: Left again.
    void ResetRemovesTheKey() {
        QVERIFY(WriteSettings(QJsonObject{{"macosOptionAsAlt", "right"}}));
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        auto window = OpenReadWindow();
        QVERIFY(window);
        QTRY_COMPARE_WITH_TIMEOUT(window->Mode(), QString("right"), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(window->BoxIndex(), RIGHT, TIMEOUT_MS);

        QVERIFY(window->Reset());
        QTRY_COMPARE_WITH_TIMEOUT(window->Mode(), QString("left"), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!Settings().contains("macosOptionAsAlt"),
                                 TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(window->BoxIndex(), LEFT, TIMEOUT_MS);
    }

    // A value that is not a mode is a problem, and the window shows Left
    // Option.
    void AnUnknownValueIsAProblemAndLeft() {
        QVERIFY(WriteSettings(QJsonObject{{"macosOptionAsAlt", "sometimes"}}));
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        auto window = OpenReadWindow();
        QVERIFY(window);
#ifdef Q_OS_MACOS
        QTRY_VERIFY_WITH_TIMEOUT(!window->Problems().isEmpty(), TIMEOUT_MS);
        QVERIFY(window->Problems().first().contains("macosOptionAsAlt"));
#else
        // Only macOS has the setting: the value is no problem there.
        QVERIFY(window->Problems().isEmpty());
#endif
        QCOMPARE(window->Mode(), QString("left"));
        QCOMPARE(window->BoxIndex(), LEFT);
    }
};

QTEST_MAIN(OptionAsAltSettingsTest)
#include "option_as_alt_settings_test.moc"
