#include "helpers/sessions_window.hpp"
#include "helpers/process_lifeline.hpp"

#include <QDeadlineTimer>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QProcessEnvironment>
#include <QQmlEngine>
#include <QSaveFile>
#include <QSignalBlocker>
#include <QTest>

#include <signal.h>

#include <algorithm>
#include <functional>
#include <mutex>
#include <optional>

#include "core/rpc_client.hpp"
#include "helpers/warning_filter.hpp"
#include "helpers/window_teardown.hpp"
#include "qml_api/sessions_model.hpp"
#include "roost/controls_style.hpp"
#include "roost/key_matcher.hpp"
#include "terminal/session_pane.hpp"

namespace roost::testing {

// Whether a roostd, perhaps still starting, answers hello at the path.
bool Greets(const QString& socketPath) {
    const QDeadlineTimer deadline(TIMEOUT_MS);
    while (!deadline.hasExpired()) {
        RpcClient client;
        QFuture<rpc::Result> hello = client.Connect(socketPath);
        if (QTest::qWaitFor([&] { return hello.isFinished(); }, TIMEOUT_MS) &&
            hello.result()) {
            return true;
        }
        QTest::qWait(20);
    }
    return false;
}

// What the terminal shows, as the VT sequences that rebuild it.
QString Screen(const std::shared_ptr<TerminalSession>& session) {
    if (!session) {
        return {};
    }
    const auto lock = session->Lock();
    return QString::fromUtf8(session->Dump(lock).value_or("dump failed"));
}

// Every warning fails the test but the ones that WarningFilter lets through.
void FailOnWarnings() { QTest::failOnWarning(WarningFilter()); }

QString Greeting(const QString& id) { return "greeting=" + id; }

QByteArray ReadFile(const QString& path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray{};
}

void SessionsWindow::Prepare() {
    Dir_ = std::make_unique<QTemporaryDir>();
    QVERIFY(Dir_->isValid());
}

void SessionsWindow::Teardown() {
    CloseWindow();
    StopDaemon();
    WithoutTerminal_ = false;
    AdapterArgs_.clear();
    WithoutCommands_.clear();
    AnswerWithoutSessionId_ = false;
    PluginsFirst_ = false;
    SpySelected_ = false;
    ListType_ = LIST;
}

bool SessionsWindow::WriteFakeClaude(const char* script) const {
    const QDir bin(Dir_->filePath("bin"));
    QFile file(bin.filePath("claude"));
    if (!bin.mkpath(".") || !file.open(QIODevice::WriteOnly) ||
        file.write(script) < 0 ||
        !file.setPermissions(QFile::ReadOwner | QFile::WriteOwner |
                             QFile::ExeOwner)) {
        return false;
    }
    file.close();
    return QFile::copy(QStringLiteral(FIXTURES_DIR "/claude_agents.json"),
                       AgentsPath()) &&
           QFile::link(FAKE_TUI_PATH, bin.filePath("fake_tui"));
}

bool SessionsWindow::ReplaceClaude(const char* script) const {
    QSaveFile file(Dir_->filePath("bin/claude"));
    if (!file.open(QIODevice::WriteOnly) || file.write(script) < 0 ||
        !file.setPermissions(QFile::ReadOwner | QFile::WriteOwner |
                             QFile::ExeOwner)) {
        return false;
    }
    return file.commit();
}

// `claude agents` lists the sessions of the fixture but those in `gone`;
// the file is replaced whole, so that no run reads half of it.
bool SessionsWindow::ListWithout(const QStringList& gone) const {
    QJsonArray left;
    for (const QJsonValue& entry :
         QJsonDocument::fromJson(
             ReadFile(QStringLiteral(FIXTURES_DIR "/claude_agents.json")))
             .array()) {
        if (!gone.contains(entry.toObject().value("id").toString())) {
            left.append(entry);
        }
    }
    QSaveFile agents(AgentsPath());
    return agents.open(QIODevice::WriteOnly) &&
           agents.write(QJsonDocument(left).toJson(QJsonDocument::Compact)) >=
               0 &&
           agents.commit();
}

// The plugins directory of the case: every built plugin but `claude`,
// `notifications` (and, when WithoutTerminal_, `terminal`) linked;
// `notifications` as the built manifest without `native`, so that the real
// notifier is never loaded by a window of these cases (a case that wants the
// notifications attaches the controller with a notifier of its own,
// AttachNotifications); and `claude` as the built
// manifest whose adapter is a script that runs the built one with a short
// --poll-ms. With the default of 3 s every change of the fake claude's list
// would cost a poll interval.
bool SessionsWindow::LinkPlugins() const {
    const QDir plugins(Dir_->filePath("plugins"));
    const QDir builtPlugins(QStringLiteral(ROOST_PLUGINS_DIR));
    if (!plugins.mkpath(".")) {
        return false;
    }
    for (const QString& id :
         builtPlugins.entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        if (id == QStringLiteral("claude") ||
            id == QStringLiteral("notifications") ||
            (id == QStringLiteral("terminal") && WithoutTerminal_)) {
            continue;
        }
        // The daemon may be started again in a case: the links are there.
        if (!plugins.exists(id) &&
            !QFile::link(builtPlugins.filePath(id), plugins.filePath(id))) {
            return false;
        }
    }
    if (!LinkNotifications(plugins)) {
        return false;
    }
    const QDir claude(plugins.filePath("claude"));
    const QString adapter =
        QStringLiteral(ROOST_PLUGINS_DIR "/claude/backend/claude-adapter");
    QFile built(QStringLiteral(ROOST_PLUGINS_DIR "/claude/plugin.json"));
    if (!claude.mkpath("backend") || !built.open(QIODevice::ReadOnly)) {
        return false;
    }
    // The manifest is kept as built, but for the commands the case takes
    // away; the script stands in for the program it runs, so a manifest that
    // runs another one is not one this helper can speed up.
    QJsonObject manifest = QJsonDocument::fromJson(built.readAll()).object();
    const QJsonArray command =
        manifest.value("backend").toObject().value("command").toArray();
    if (command.isEmpty() || command.first().toString() !=
                                 QStringLiteral("backend/claude-adapter")) {
        return false;
    }
    if (!WithoutCommands_.isEmpty()) {
        QJsonObject contributes = manifest.value("contributes").toObject();
        QJsonArray kept;
        for (const QJsonValue& entry :
             contributes.value("commands").toArray()) {
            if (!WithoutCommands_.contains(
                    entry.toObject().value("id").toString())) {
                kept.append(entry);
            }
        }
        contributes.insert("commands", kept);
        manifest.insert("contributes", contributes);
    }
    if (ClaudeWithoutChat_) {
        QJsonObject contributes = manifest.value("contributes").toObject();
        QJsonArray agents;
        for (const QJsonValue& entry : contributes.value("agents").toArray()) {
            QJsonObject agent = entry.toObject();
            QJsonArray capabilities;
            for (const QJsonValue& capability :
                 agent.value("capabilities").toArray()) {
                if (capability.toString() != QStringLiteral("chat")) {
                    capabilities.append(capability);
                }
            }
            agent.insert("capabilities", capabilities);
            agents.append(agent);
        }
        contributes.insert("agents", agents);
        manifest.insert("contributes", contributes);
    }
    const QByteArray manifestJson = QJsonDocument(manifest).toJson();
    QString adapterCommand =
        QStringLiteral("'%1' --poll-ms %2").arg(adapter).arg(POLL_MS);
    for (const QString& argument : AdapterArgs_) {
        adapterCommand += QStringLiteral(" '%1'").arg(argument);
    }
    adapterCommand += QStringLiteral(" \"$@\"");
    QString run = QStringLiteral("exec ") + adapterCommand;
    if (AnswerWithoutSessionId_) {
        // The adapter answers a start without the id of the session: its
        // result is the one with an id followed by the title and nothing
        // else, which the lines of the list never are.
        run = adapterCommand +
              QStringLiteral(
                  " | perl -pe 'BEGIN { $| = 1 } "
                  "s/\"id\":\"[^\"]*\",(\"title\":\"[^\"]*\"\\}\\})/$1/'");
    }
    const QByteArray shell = ("#!/bin/sh\n" + run + "\n").toUtf8();
    QFile script(claude.filePath("backend/claude-adapter"));
    QFile json(claude.filePath("plugin.json"));
    return script.open(QIODevice::WriteOnly) &&
           script.write(shell) == shell.size() &&
           script.setPermissions(QFile::ReadOwner | QFile::WriteOwner |
                                 QFile::ExeOwner) &&
           json.open(QIODevice::WriteOnly) &&
           json.write(manifestJson) == manifestJson.size();
}

// `notifications`: its backend and QML linked from the built plugin, and the
// built manifest without the `native` key.
bool SessionsWindow::LinkNotifications(const QDir& plugins) const {
    const QDir built(QStringLiteral(ROOST_PLUGINS_DIR "/notifications"));
    const QDir notifications(plugins.filePath("notifications"));
    QFile manifestFile(built.filePath("plugin.json"));
    if (!notifications.mkpath(".") || !manifestFile.open(QIODevice::ReadOnly)) {
        return false;
    }
    for (const QString& part :
         {QStringLiteral("backend"), QStringLiteral("qml")}) {
        if (!notifications.exists(part) &&
            !QFile::link(built.filePath(part), notifications.filePath(part))) {
            return false;
        }
    }
    QJsonObject manifest =
        QJsonDocument::fromJson(manifestFile.readAll()).object();
    if (!manifest.contains("native")) {
        return false;
    }
    manifest.remove("native");
    QSaveFile json(notifications.filePath("plugin.json"));
    return json.open(QIODevice::WriteOnly) &&
           json.write(QJsonDocument(manifest).toJson()) >= 0 && json.commit();
}

bool SessionsWindow::StartDaemon() {
    if (!LinkPlugins()) {
        return false;
    }
    QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
    environment.insert("ROOST_SOCKET", SocketPath());
    environment.insert("ROOST_CONFIG", Dir_->filePath("config"));
    // Never the real ~/.claude/jobs.
    environment.insert("ROOST_CLAUDE_JOBS_DIR", Dir_->filePath("jobs"));
    environment.insert("ROOST_PLUGINS_PATH", Dir_->filePath("plugins"));
    environment.insert(
        "PATH", Dir_->filePath("bin") + u':' + environment.value("PATH"));
    Daemon_ = std::make_unique<QProcess>();
    Daemon_->setProcessEnvironment(environment);
    RelayStandardError(*Daemon_);
    if (!Lifeline_.Attach(*Daemon_)) {
        return false;
    }
    Daemon_->start(ROOSTD_PATH, {});
    return Daemon_->waitForStarted(TIMEOUT_MS) && Greets(SocketPath());
}

// roostd ends the way it does at a SIGTERM. Its backends are processes of
// the same build, a sanitizer makes their exit take seconds:
// ROOST_TEST_TIMEOUT_SCALE (default 1) stretches this ceiling, never a wait
// for a state.
void SessionsWindow::StopDaemon() {
    if (Daemon_ && Daemon_->state() != QProcess::NotRunning) {
        QCOMPARE(::kill(static_cast<pid_t>(Daemon_->processId()), SIGTERM), 0);
        const int scale =
            qEnvironmentVariableIntValue("ROOST_TEST_TIMEOUT_SCALE");
        QVERIFY(Daemon_->waitForFinished(TIMEOUT_MS * std::max(scale, 1)));
        QCOMPARE(Daemon_->exitStatus(), QProcess::NormalExit);
        QCOMPARE(Daemon_->exitCode(), 0);
    }
    Daemon_.reset();
}

// The window of the shell, connected to the daemon, with the panels
// loaded; waits until both slots hold theirs and the list has its rows
// (`rows`, none when the sessions cannot be listed or `empty` says the
// list starts without any).
void SessionsWindow::Boot(int rows, const char* claude, bool empty,
                          const std::function<bool()>& beforeStart) {
    QVERIFY(WriteFakeClaude(claude));
    if (empty) {
        QVERIFY(ListWithout(ORDER));
    }
    if (beforeStart) {
        QVERIFY(beforeStart());
    }
    QVERIFY(StartDaemon());
    OpenWindow();
    if (QTest::currentTestFailed()) {
        return;
    }
    QTRY_COMPARE_WITH_TIMEOUT(Count(), rows, TIMEOUT_MS);
    QTRY_COMPARE_WITH_TIMEOUT(Cursor(), rows > 0 ? 0 : NO_CURSOR, TIMEOUT_MS);
    // The list shows its rows before the stored document is read, and the
    // status says "Loading sessions…" until then; a document written
    // before the read is not seen by the panel (the store keeps no copy
    // of a document nobody has read, so it forwards no change of it).
    QTRY_VERIFY_WITH_TIMEOUT(PanelOf(LIST)
                                 ->findChild<QObject*>("sessionsModel")
                                 ->property("ready")
                                 .toBool(),
                             TIMEOUT_MS);
    // `loaded` is set after the model's reset, and the panel settles only
    // later; until then it drops Enter.
    QTRY_VERIFY_WITH_TIMEOUT(!PanelOf(LIST)->property("resetting").toBool(),
                             TIMEOUT_MS);
}

void SessionsWindow::SelectStyleOnce() {
    static std::once_flag styleSelected;
    std::call_once(styleSelected, roost::SelectControlsStyle);
}

// A window of the shell, connected to the running daemon, with the panels
// loaded; waits until both slots hold theirs and the list has its first
// sessions.
void SessionsWindow::OpenWindow() {
    SelectStyleOnce();
    Api_ = std::make_unique<api::Api>();
    Engine_ = std::make_unique<QQmlApplicationEngine>();
    Singleton_ =
        Engine_->singletonInstance<RoostSingleton*>("Roost.Api", "Roost");
    QVERIFY(Singleton_ != nullptr);
    Singleton_->setApi(*Api_);
    KeyMatcher_ =
        std::make_unique<KeyMatcher>(Api_->Keymap(), Api_->Commands());
    std::optional<QSignalBlocker> unheard;
    if (ConnectedAfterPlugins_) {
        unheard.emplace(Api_.get());
    }
    Api_->Connect(SocketPath());
    Engine_->loadFromModule("Roost.Shell", "Main");
    QVERIFY(!Engine_->rootObjects().isEmpty());
    if (PluginsFirst_ || ConnectedAfterPlugins_) {
        QTRY_VERIFY_WITH_TIMEOUT(Api_->Plugins().IsLoaded(), TIMEOUT_MS);
    }
    const auto sayConnected = [&] {
        QVERIFY(Api_->IsConnected());
        QVERIFY(!Singleton_->connected());
        unheard.reset();
        emit Api_->Connected();
    };
    if (unheard && !ConnectedAfterPanels_) {
        sayConnected();
        if (QTest::currentTestFailed()) {
            return;
        }
    }
    Natives_ = std::make_unique<roost::sdk_host::NativePlugins>(*Api_);
    Loader_ = std::make_unique<PluginLoader>(*Engine_, Api_->Plugins(),
                                             *Singleton_, *Natives_);
    Shell_ = std::make_unique<Shell>(*Engine_->rootObjects().first(), *Loader_,
                                     *Api_, SocketPath());
    // One round of events at a time until the list panel is there, so that
    // the spy is on before the list and the document come.
    const QDeadlineTimer panelDeadline(TIMEOUT_MS);
    while (!WatchSelectedOnLoad() && !panelDeadline.hasExpired()) {
        QCoreApplication::processEvents(QEventLoop::AllEvents);
    }
    QTRY_VERIFY_WITH_TIMEOUT(
        PanelOf(ListType_) != nullptr &&
            (WithoutTerminal_ || PanelOf(TERMINAL) != nullptr),
        TIMEOUT_MS);
    if (unheard) {
        sayConnected();
        if (QTest::currentTestFailed()) {
            return;
        }
    }
    QTRY_COMPARE_WITH_TIMEOUT(Root()->property("connection").toString(),
                              QString("connected"), TIMEOUT_MS);
    auto* window = qobject_cast<QQuickWindow*>(Root());
    QVERIFY(window != nullptr);
    QVERIFY(QTest::qWaitForWindowExposed(window));
    QVERIFY(QTest::qWaitForWindowActive(window));
    // The first list waits for the first poll of the claude adapter, and the
    // adapter itself gives a poll 20 s (AdapterOptions::PollTimeout): a shorter
    // limit here calls a slow poll a hang.
    constexpr int firstPollMs = 20000;
    QTRY_VERIFY_WITH_TIMEOUT(Singleton_->sessions()->loaded(),
                             firstPollMs + TIMEOUT_MS);
    QTRY_VERIFY_WITH_TIMEOUT(Api_->Keymap().IsLoaded(), TIMEOUT_MS);
}

// Whether the list panel is loaded; with SpySelected_, the first time it
// is, every change of its `selected` is recorded, before any list is in.
bool SessionsWindow::WatchSelectedOnLoad() {
    QQuickItem* panel = PanelOf(ListType_);
    if (panel != nullptr && SpySelected_ && !SelectedSpy_) {
        SelectedSpy_ =
            std::make_unique<QSignalSpy>(panel, SIGNAL(selectedChanged()));
    }
    return panel != nullptr;
}

notifications::WindowNotifications& SessionsWindow::AttachNotifications(
    notifications::DesktopNotifier& notifier) {
    WindowMethods_ = std::make_unique<WindowMethods>(*Api_, *Window());
    NotificationsHost_ =
        std::make_unique<roost::sdk_host::Host>(*Api_, "notifications");
    NotificationsSdk_ =
        std::make_unique<roost::sdk::Host>(NotificationsHost_->Table());
    Notifications_ = std::make_unique<notifications::WindowNotifications>(
        *NotificationsSdk_, notifier,
        QStringLiteral("sessions-window-notifications"));
    return *Notifications_;
}

// The window goes, the daemon stays: the shell before the loader, the
// loader before the engine, which holds the terminal that closes its
// session through the API.
void SessionsWindow::CloseWindow() {
    Notifications_.reset();
    NotificationsSdk_.reset();
    NotificationsHost_.reset();
    WindowMethods_.reset();
    SelectedSpy_.reset();
    KeyMatcher_.reset();
    Shell_.reset();
    Loader_.reset();
    Natives_.reset();
    // The window stops rendering before it is destroyed.
    QuiesceWindows(Engine_ ? Engine_->rootObjects() : QObjectList{});
    Engine_.reset();
    Singleton_ = nullptr;
    Api_.reset();
}

QList<QQuickItem*> SessionsWindow::LiveSlots() {
    QList<QQuickItem*> live;
    for (auto* item : Root()->findChildren<QQuickItem*>("panelSlot")) {
        if (item->window() != nullptr) {
            live.append(item);
        }
    }
    return live;
}

QList<QQuickItem*> SessionsWindow::ItemsNamed(const QString& name) {
    QList<QQuickItem*> found;
    const std::function<void(QQuickItem*)> collect = [&](QQuickItem* item) {
        for (QQuickItem* child : item->childItems()) {
            if (child->objectName() == name) {
                found.append(child);
            }
            collect(child);
        }
    };
    collect(Window()->contentItem());
    return found;
}

QQuickItem* SessionsWindow::Slot(const QString& type) {
    for (auto* item : LiveSlots()) {
        if (item->property("panelType").toString() == type) {
            return item;
        }
    }
    return nullptr;
}

QQuickItem* SessionsWindow::PanelOf(const QString& type) {
    QQuickItem* slot = Slot(type);
    return slot == nullptr ? nullptr
                           : slot->property("panel").value<QQuickItem*>();
}

QQuickItem* SessionsWindow::SlotHolding(QQuickItem* panel) {
    while (panel != nullptr && panel->objectName() != "panelSlot") {
        panel = panel->parentItem();
    }
    return panel;
}

QQuickItem* SessionsWindow::ListView() {
    return PanelOf(LIST)->findChild<QQuickItem*>("sessionList");
}

// The model of the list: its rows are headers and sessions.
QAbstractItemModel* SessionsWindow::List() {
    return PanelOf(LIST)->findChild<QAbstractItemModel*>("sessionsModel");
}

QVariant SessionsWindow::Role(int row, const QByteArray& name) {
    QAbstractItemModel* list = List();
    return list->data(list->index(row, 0),
                      list->roleNames().key(name, Qt::DisplayRole));
}

// The rows of the sessions, in the order of the list.
QList<int> SessionsWindow::SessionRows() {
    QList<int> rows;
    for (int row = 0; row < List()->rowCount(); ++row) {
        if (Role(row, "kind").toString() == "session") {
            rows << row;
        }
    }
    return rows;
}

void SessionsWindow::PinListClock(const QString& id, qint64 afterMs) {
    qint64 since = 0;
    QTRY_VERIFY_WITH_TIMEOUT(
        [&] {
            const int session = static_cast<int>(Ids().indexOf(id));
            since = session < 0
                        ? 0
                        : Role(ViewRow(session), "waitingSince").toLongLong();
            return since > 0;
        }(),
        TIMEOUT_MS);
    QQuickItem* panel = PanelOf(LIST);
    QVERIFY(panel != nullptr);
    QObject* timer = panel->findChild<QObject*>("sessionsMinuteTimer");
    QVERIFY(timer != nullptr);
    QVERIFY(timer->setProperty("running", false));
    QVERIFY(panel->setProperty("nowMs", double(since + afterMs)));
}

// The number of the session under the cursor; NO_CURSOR without one,
// ON_HEADER on a header.
int SessionsWindow::Cursor() {
    const int row = CursorRow();
    if (row < 0) {
        return NO_CURSOR;
    }
    const auto at = SessionRows().indexOf(row);
    return at < 0 ? ON_HEADER : static_cast<int>(at);
}

void SessionsWindow::Invoke(const char* method, const QString& argument) {
    QVERIFY(
        QMetaObject::invokeMethod(List(), method, Q_ARG(QString, argument)));
}

// The kind of every row, "header" or "session", in the order of the list.
QStringList SessionsWindow::Kinds() {
    QStringList kinds;
    for (int row = 0; row < List()->rowCount(); ++row) {
        kinds << Role(row, "kind").toString();
    }
    return kinds;
}

// What the list stored for the plugin, as the daemon keeps it.
QJsonObject SessionsWindow::StoredDocument() {
    return QJsonDocument::fromJson(
               ReadFile(Dir_->filePath("config/sessions.json")))
        .object();
}

QQuickItem* SessionsWindow::ListStatus() {
    return PanelOf(LIST)->findChild<QQuickItem*>("sessionsStatus");
}

QString SessionsWindow::ListStatusNow() {
    return ListStatus()->property("text").toString();
}

QString SessionsWindow::UnavailableNow() {
    return PanelOf(LIST)
        ->findChild<QQuickItem*>("sessionsUnavailable")
        ->property("text")
        .toString();
}

// The id of the row of the model, whatever the view shows.
QString SessionsWindow::IdAt(int session) {
    return Role(ViewRow(session), "id").toString();
}

// The ids of the list's sessions, in its order.
QStringList SessionsWindow::Ids() {
    QStringList ids;
    for (int session = 0; session < Count(); ++session) {
        ids << IdAt(session);
    }
    return ids;
}

// The id of the session in the list's output `selected`; empty without one.
QString SessionsWindow::SelectedId() {
    return PanelOf(LIST)->property("selected").toMap().value("id").toString();
}

// The delegate of the view's row; of the session's number below.
QQuickItem* SessionsWindow::ViewItem(int viewRow) {
    QQuickItem* item = nullptr;
    QMetaObject::invokeMethod(ListView(), "itemAtIndex",
                              Q_RETURN_ARG(QQuickItem*, item),
                              Q_ARG(int, viewRow));
    return item;
}

QString SessionsWindow::RowText(int row, const QString& objectName) {
    QQuickItem* item = RowItem(row);
    QQuickItem* text =
        item == nullptr ? nullptr : item->findChild<QQuickItem*>(objectName);
    return text == nullptr ? QString{} : text->property("text").toString();
}

QString SessionsWindow::RowDetail(int row) {
    const QString path = RowText(row, "sessionDetailPath");
    return RowText(row, "sessionDetail") +
           (path.isEmpty() ? QString{} : " · " + path);
}

TerminalItem* SessionsWindow::Terminal() {
    return PanelOf(TERMINAL)->findChild<TerminalItem*>("terminal");
}

QQuickItem* SessionsWindow::StatusText() {
    return PanelOf(TERMINAL)->findChild<QQuickItem*>("terminalStatus");
}

// Records "<status>|<text>" at each change of the terminal's status, from
// now on, so that a state that passes quickly is still seen.
void SessionsWindow::Watch() {
    Changes_.clear();
    connect(Terminal(), &TerminalItem::statusChanged, this, [this] {
        Changes_ << Status() + "|" + StatusText()->property("text").toString();
    });
}

bool SessionsWindow::Opened() const {
    return std::ranges::any_of(Changes_, [](const QString& change) {
        return change.startsWith("opening|");
    });
}

// What the session in the terminal shows now; empty without one.
QString SessionsWindow::ScreenNow() {
    const auto* pane = Terminal()->findChild<SessionPane*>();
    return pane == nullptr ? QString{} : Screen(pane->Session());
}

// Waits until the session has had its queries answered.
void SessionsWindow::Settle() {
    QTRY_VERIFY_WITH_TIMEOUT(ScreenNow().contains(ANSWERED_ONCE), TIMEOUT_MS);
}

// A tap on the row's delegate, through the window: a quarter of the way in
// and in the middle of its height, over the title, where the row's own tap
// is. The centre is no safe point: the mark of the pull requests and the
// buttons lie on the right half, and at a large font the mark reaches the
// centre.
void SessionsWindow::TapRow(int row) {
    QQuickItem* item = RowItem(row);
    QVERIFY(item != nullptr);
    QTest::mouseClick(
        Window(), Qt::LeftButton, Qt::NoModifier,
        item->mapToScene(QPointF(item->width() / 4, item->height() / 2))
            .toPoint());
}

void SessionsWindow::Press(Qt::Key key, Qt::KeyboardModifiers modifiers) {
    QTest::keyClick(Window(), key, modifiers);
}

bool SessionsWindow::KeyIsUnbound(Qt::Key key,
                                  Qt::KeyboardModifiers modifiers) {
    api::KeymapService& keymap = Api_->Keymap();
    if (!QTest::qWaitFor([&] { return keymap.IsLoaded(); }, TIMEOUT_MS)) {
        return false;
    }
    const QKeyEvent event(QEvent::KeyPress, key, modifiers);
    const std::optional<KeyChord> chord = KeyMatcher::ChordOf(event);
    return !chord || !keymap.Binds(*chord);
}

void SessionsWindow::PressListCommand(Qt::Key key,
                                      Qt::KeyboardModifiers modifiers) {
    const bool shift = modifiers.testFlag(Qt::ShiftModifier);
    // Qt's Control is Command on macOS.
#ifdef Q_OS_MACOS
    constexpr Qt::KeyboardModifiers windowKey = Qt::ControlModifier;
    constexpr Qt::Key archiveKey = Qt::Key_Backspace;
    constexpr Qt::KeyboardModifiers archiveModifiers = Qt::ControlModifier;
    constexpr Qt::KeyboardModifiers searchModifiers = Qt::ControlModifier;
    constexpr Qt::KeyboardModifiers removeModifiers =
        Qt::ControlModifier | Qt::ShiftModifier;
    constexpr Qt::Key removeKey = Qt::Key_Backspace;
#else
    constexpr Qt::KeyboardModifiers windowKey =
        Qt::ControlModifier | Qt::ShiftModifier;
    constexpr Qt::Key archiveKey = Qt::Key_Delete;
    constexpr Qt::KeyboardModifiers archiveModifiers = Qt::NoModifier;
    constexpr Qt::KeyboardModifiers searchModifiers =
        Qt::ControlModifier | Qt::ShiftModifier;
    constexpr Qt::KeyboardModifiers removeModifiers =
        Qt::ControlModifier | Qt::ShiftModifier;
    constexpr Qt::Key removeKey = Qt::Key_Delete;
#endif
    const auto byPalette = [this](const QString& command) {
        const QFuture<rpc::Result> ran = Api_->Commands().RunByPerson(command);
        QTRY_VERIFY_WITH_TIMEOUT(ran.isFinished(), TIMEOUT_MS);
    };
    if (modifiers != Qt::NoModifier && modifiers != Qt::ShiftModifier) {
        Press(key, modifiers);
        return;
    }
    switch (key) {
        case Qt::Key_D:
            Press(removeKey, removeModifiers);
            return;
        case Qt::Key_R:
            if (shift) {
                byPalette(QStringLiteral("claude.respawnAll"));
            } else {
                Press(Qt::Key_R, windowKey);
            }
            return;
        case Qt::Key_X:
            Press(archiveKey, archiveModifiers);
            return;
        case Qt::Key_Slash:
            Press(Qt::Key_F, searchModifiers);
            return;
        case Qt::Key_J:
            Press(Qt::Key_Down);
            return;
        case Qt::Key_K:
            Press(Qt::Key_Up);
            return;
        case Qt::Key_Question:
            byPalette(QStringLiteral("sessions.help"));
            return;
        case Qt::Key_A:
            byPalette(QStringLiteral("sessions.nextTab"));
            return;
        case Qt::Key_O:
            byPalette(QStringLiteral("sessions.nextSort"));
            return;
        case Qt::Key_V:
            byPalette(QStringLiteral("sessions.toggleArchive"));
            return;
        case Qt::Key_M:
            byPalette(QStringLiteral("sessions.toggleCompact"));
            return;
        case Qt::Key_P:
            byPalette(QStringLiteral("sessions.pinCategory"));
            return;
        case Qt::Key_Z:
            if (shift) {
                byPalette(QStringLiteral("sessions.unfoldAll"));
            } else {
                Press(Qt::Key_Left);
            }
            return;
        case Qt::Key_C:
            byPalette(QStringLiteral("sessions.setCategory"));
            return;
        case Qt::Key_E:
            byPalette(QStringLiteral("sessions.rename"));
            return;
        case Qt::Key_Comma:
        case Qt::Key_Less:
            byPalette(QStringLiteral("sessions.narrower"));
            return;
        case Qt::Key_Period:
        case Qt::Key_Greater:
            byPalette(QStringLiteral("sessions.wider"));
            return;
        default:
            Press(key, modifiers);
    }
}

// A press of a physical key on another layout: the Qt key and the text are
// the letter typed, and the event carries the native codes of both
// platforms (the macOS virtual key, the xkb keycode).
void SessionsWindow::PressNative(int key, const QString& text, quint32 mac,
                                 quint32 xkb, Qt::KeyboardModifiers modifiers) {
    QKeyEvent event(QEvent::KeyPress, key, modifiers, xkb, mac, 0x100, text);
    event.setAccepted(false);
    QCoreApplication::sendEvent(Window(), &event);
}

// The panel drops Enter while its list is being replaced. The wait ends in a
// turn of the event loop in which no reset is under way; what the caller does
// next in that turn (the checks, the press) cannot meet one, as a reset starts
// from an event of its own.
void SessionsWindow::WaitUntilSettled() {
    const QQuickItem* panel = PanelOf(LIST);
    QVERIFY(panel != nullptr && panel->property("resetting").isValid());
    QTRY_VERIFY_WITH_TIMEOUT(!panel->property("resetting").toBool(),
                             TIMEOUT_MS);
}

// Each round is an event queued behind everything queued before it, so a
// call a panel deferred runs before the round ends; the calls those make are
// the next rounds'. The panels defer at most a few calls deep.
void SessionsWindow::FlushDeferredCalls() {
    constexpr int rounds = 5;
    for (int round = 0; round < rounds; ++round) {
        bool ran = false;
        QMetaObject::invokeMethod(
            this, [&ran] { ran = true; }, Qt::QueuedConnection);
        QTRY_VERIFY_WITH_TIMEOUT(ran, TIMEOUT_MS);
    }
}

// A document of a plugin that is not loaded is not cached, so that Get asks
// roostd, which answers with an error: a round trip that changes nothing. The
// future finishes in the IO thread; the continuation runs in this one, queued
// after the answers delivered before it.
void SessionsWindow::WaitForEffects() {
    const auto answered = std::make_shared<bool>(false);
    // What the deferred calls send (a sync after scheduleSync, a callback in
    // the second hop of an answer) must be on the connection before the
    // barrier request, and what the answers defer must run after it.
    FlushDeferredCalls();
    if (QTest::currentTestFailed()) {
        return;
    }
    Api_->Store()
        .Get(QStringLiteral("barrier"))
        .then(this, [answered](const rpc::Result&) { *answered = true; });
    QTRY_VERIFY_WITH_TIMEOUT(*answered, TIMEOUT_MS);
    FlushDeferredCalls();
}

void SessionsWindow::PressWhenSettled(Qt::Key key,
                                      Qt::KeyboardModifiers modifiers) {
    WaitUntilSettled();
    if (QTest::currentTestFailed()) {
        return;
    }
    Press(key, modifiers);
}

// Moves the cursor to the row and opens it with Return; waits until the
// session is open in the terminal.
void SessionsWindow::OpenRow(int row) {
    while (Cursor() < row) {
        Press(Qt::Key_Down);
    }
    while (Cursor() > row) {
        Press(Qt::Key_Up);
    }
    QTRY_COMPARE_WITH_TIMEOUT(Cursor(), row, TIMEOUT_MS);
    WaitUntilSettled();
    QCOMPARE(Cursor(), row);
    Press(Qt::Key_Return);
    QTRY_COMPARE_WITH_TIMEOUT(Status(), QString("open"), TIMEOUT_MS);
    QCOMPARE(SelectedId(), IdAt(row));
    Settle();
}

// Ctrl+\ from the terminal; waits until the list has the keyboard.
void SessionsWindow::BackToList() {
    Press(Qt::Key_Backslash, CONTROL_KEY);
    QTRY_VERIFY_WITH_TIMEOUT(ListView()->hasActiveFocus(), TIMEOUT_MS);
}

QStringList SessionsWindow::Problems() {
    return Root()->property("problems").toStringList();
}

// Auto-repeat of a key held down: the press arrives with `autorep` set.
void SessionsWindow::PressRepeated(Qt::Key key, Qt::KeyboardModifiers modifiers,
                                   const QString& text) {
    QKeyEvent event(QEvent::KeyPress, key, modifiers, text, true);
    QVERIFY(QCoreApplication::sendEvent(Window(), &event));
}

bool SessionsWindow::PressAccepted(Qt::Key key,
                                   Qt::KeyboardModifiers modifiers) {
    QKeyEvent event(QEvent::KeyPress, key, modifiers);
    event.setAccepted(false);
    QCoreApplication::sendEvent(Window(), &event);
    return event.isAccepted();
}

// Until the panel has nothing left to write: it writes the document by
// itself after it is ready (the first read, then the open session once the
// list is in), one write at a time, the next one sent when the answer to
// the last comes. A write of a plugin made before that is stored between
// the panel's own, and the stale one that follows it comes back as a
// foreign change that replaces what the plugin wrote. The panel says when
// none is in flight or waiting (`saving`); the answer of a write comes
// after its change event, so nothing of it is still on its way. The
// round trips of the requests of the test are not a measure of that: the
// panel's follow-up is sent several event loop turns after the answer
// that ends the last write.
void SessionsWindow::WaitForThePanelToStopWriting() {
    QTRY_VERIFY_WITH_TIMEOUT(PanelOf(LIST)->property("restored").toBool(),
                             TIMEOUT_MS);
    QObject* model = PanelOf(LIST)->findChild<QObject*>("sessionsModel");
    QVERIFY2(model != nullptr, "the list panel has no sessionsModel");
    QTRY_VERIFY_WITH_TIMEOUT(!model->property("saving").toBool(), TIMEOUT_MS);
}

}  // namespace roost::testing
