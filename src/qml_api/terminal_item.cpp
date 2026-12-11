#include "qml_api/terminal_item.hpp"

#include <QClipboard>
#include <QDesktopServices>
#include <QGuiApplication>
#include <QInputMethodEvent>
#include <QJSValue>
#include <QKeyEvent>
#include <QLoggingCategory>
#include <QMimeData>
#include <QMouseEvent>
#include <QQmlEngine>
#include <QQuickWindow>
#include <QRegularExpression>
#include <QSGRectangleNode>
#include <QStyleHints>
#include <QUrl>
#include <QWheelEvent>
#include <QtLogging>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <utility>

#include "api/api.hpp"
#include "core/vt_terminal.hpp"
#include "qml_api/roost_singleton.hpp"

namespace roost {

namespace {

// A path as the shell reads it back as one word: the characters it treats
// specially get a backslash, as Ghostty does for a file that is pasted (a
// `~` too where the path starts with one: a relative name would expand).
// A backslash cannot make a control character safe: LF is Enter when the
// program does not take bracketed paste, ETX is Ctrl+C. Such a path is not
// pasted at all, see hasControlCharacter.
QString shellEscape(const QString& path) {
    static const QString SPECIAL = QStringLiteral("\\ ()[]{}<>\"'`!#$&;|*?");
    QString escaped;
    escaped.reserve(path.size());
    for (const QChar c : path) {
        if (SPECIAL.contains(c) || (c == u'~' && escaped.isEmpty())) {
            escaped.append(u'\\');
        }
        escaped.append(c);
    }
    return escaped;
}

// A control character (C0 or DEL) in a name: the terminal would take it for a
// key, not for a letter of the name.
bool hasControlCharacter(const QString& text) {
    return std::ranges::any_of(text, [](const QChar c) {
        return c.unicode() < 0x20 || c.unicode() == 0x7f;
    });
}

// What the window logs about its terminal, to debug a switch of sessions: ids
// and agent names, statuses and the order of events. Never terminal output,
// input or the environment. Debug lines are off unless asked for
// (QT_LOGGING_RULES="roost.terminal.debug=true").
Q_LOGGING_CATEGORY(TerminalCategory, "roost.terminal", QtInfoMsg)

// Rows a notch of a wheel scrolls; Ghostty's default for a wheel that is not
// a trackpad. Qt reports a notch as 120 units.
constexpr qreal ROWS_PER_NOTCH = 3;
constexpr qreal UNITS_PER_NOTCH = 120;

// Ghostty's selection scroll runs on a 15 ms timer.
constexpr int AUTOSCROLL_INTERVAL_MS = 15;

// The whole units in `pending` plus `delta`; what is left stays in `pending`.
// Truncates toward zero, so the remainder keeps the sign of the movement.
int takeWhole(qreal& pending, qreal delta, int unit) {
    if (unit <= 0) {
        return 0;
    }
    pending += delta;
    const auto whole = static_cast<int>(pending / unit);
    pending -= static_cast<qreal>(whole) * unit;
    return whole;
}

// The button a motion is reported with: the first one held.
EMouseButton heldButton(Qt::MouseButtons buttons) {
    for (const auto button : {Qt::LeftButton, Qt::MiddleButton, Qt::RightButton,
                              Qt::BackButton, Qt::ForwardButton}) {
        if (buttons.testFlag(button)) {
            return MapQtMouseButton(button);
        }
    }
    return EMouseButton::None;
}

// The modifier a link is opened with: Command on macOS, Control on Linux, as
// in Ghostty. Qt calls both Qt::ControlModifier (see QtKeyOptions).
bool holdsLinkModifier(Qt::KeyboardModifiers modifiers) {
    return modifiers.testFlag(Qt::ControlModifier);
}

// The modifiers once the key of the event is down or up: a key event of a
// modifier itself does not say that modifier the same way on every platform.
Qt::KeyboardModifiers modifiersAfter(const QKeyEvent& event) {
    Qt::KeyboardModifiers modifiers = event.modifiers();
    if (event.key() == Qt::Key_Control) {
        modifiers.setFlag(Qt::ControlModifier,
                          event.type() == QEvent::KeyPress);
    }
    return modifiers;
}

// The schemes a click on a link opens; a program could point a link at
// anything else (file:, a custom scheme that starts an application).
bool opensScheme(const QString& scheme) {
    return scheme == u"http" || scheme == u"https" || scheme == u"mailto";
}

// A URI as the tooltip shows it: fully encoded, so that a space, a bidi
// control or a look-alike letter of another script is an escape or punycode
// rather than text that reads as another address. One that is no URL to
// QUrl has every byte outside printable ASCII escaped.
QString shownUri(const QString& uri) {
    const QUrl url(uri);
    if (url.isValid()) {
        return url.toString(QUrl::FullyEncoded);
    }
    return QString::fromLatin1(
        QUrl::toPercentEncoding(uri, "!#$&'()*+,/:;=?@[]~"));
}

// The text of a status, as QML reads it.
QString statusName(EPaneStatus status) {
    switch (status) {
        case EPaneStatus::None:
            return QStringLiteral("none");
        case EPaneStatus::Opening:
            return QStringLiteral("opening");
        case EPaneStatus::Open:
            return QStringLiteral("open");
        case EPaneStatus::Ended:
            return QStringLiteral("ended");
        case EPaneStatus::Failed:
            return QStringLiteral("failed");
        case EPaneStatus::Disconnected:
            return QStringLiteral("disconnected");
    }
    return QStringLiteral("none");
}

// A JS object arrives as a QVariantMap, null and undefined as an invalid or
// null variant, and a value of type var may come wrapped as a QJSValue.
bool isNullRef(const QVariant& value) {
    return !value.isValid() || value.isNull() ||
           value.metaType() == QMetaType::fromType<std::nullptr_t>();
}

// The agent or id of a ref: a non-empty string, or empty if it is not.
QString refField(const QVariantMap& ref, const QString& name) {
    const QVariant value = ref.value(name);
    return value.metaType().id() == QMetaType::QString ? value.toString()
                                                       : QString();
}

}  // namespace

TerminalItem::TerminalItem(QQuickItem* parent) : QQuickItem(parent) {
    setFlag(ItemHasContents);
    setActiveFocusOnTab(true);
    setFlag(ItemAcceptsInputMethod);
    setAcceptedMouseButtons(Qt::AllButtons);
    // Motion with no button held is a report in any-event mode.
    setAcceptHoverEvents(true);
    if (auto encoder = VtKeyEncoder::Create()) {
        KeyEncoder_.emplace(std::move(*encoder));
        KeyEncoder_->SetMacosOptionAsAlt(KeyOptions_.OptionAsAlt);
    } else {
        qWarning("TerminalItem: %s; keys are not sent to the program",
                 qPrintable(encoder.error()));
    }
    if (auto encoder = VtMouseEncoder::Create()) {
        MouseEncoder_.emplace(std::move(*encoder));
    } else {
        qWarning("TerminalItem: %s; the mouse is not sent to the program",
                 qPrintable(encoder.error()));
    }
    AutoscrollTimer_.setInterval(AUTOSCROLL_INTERVAL_MS);
    connect(&AutoscrollTimer_, &QTimer::timeout, this,
            &TerminalItem::autoscrollTick);
    // An item made with a parent is in its window before this, and the
    // change did not come to itemChange; later ones do.
    watchWindow(window());
}

QString TerminalItem::logLabel(bool hasSession) const {
    if (!hasSession) {
        return QStringLiteral("none");
    }
    if (Pane_ && Pane_->Key()) {
        return Pane_->Key()->Agent + u'/' + Pane_->Key()->Id;
    }
    if (SessionRef_.isValid()) {
        const QVariantMap ref = SessionRef_.toMap();
        return ref.value(QStringLiteral("agent")).toString() + u'/' +
               ref.value(QStringLiteral("id")).toString();
    }
    return QStringLiteral("unkeyed");
}

void TerminalItem::setSession(std::shared_ptr<TerminalSession> session) {
    const QString label = logLabel(session != nullptr);
    qCInfo(TerminalCategory, "setSession %s -> %s", qPrintable(LoggedSession_),
           qPrintable(label));
    LoggedSession_ = label;
    PaintLogPending_ = session != nullptr;
    // The old gesture is not the new session's, nor is its link.
    endDrag();
    PressedLink_.reset();
    const bool hadCell = !hoveredLinkCell().isNull();
    LinkCell_.reset();
    showLink(std::nullopt);
    if (hadCell) {
        emit hoveredLinkCellChanged();
    }
    Session_ = std::move(session);
    syncHasSelection();
    syncEffects(true);
    // The old session's rows are still in the scene; a clean session on the
    // same grid would leave them there.
    Renderer_.Invalidate();
    update();
}

void TerminalItem::setSessionRef(const QVariant& ref) {
    QVariant value = ref;
    if (value.metaType() == QMetaType::fromType<QJSValue>()) {
        value = value.value<QJSValue>().toVariant();
    }
    QVariant accepted;
    bool invalid = false;
    if (!isNullRef(value)) {
        const QVariantMap map = value.toMap();
        const QString agent = refField(map, QStringLiteral("agent"));
        const QString id = refField(map, QStringLiteral("id"));
        if (agent.isEmpty() || id.isEmpty()) {
            invalid = true;
        } else {
            accepted = QVariantMap{{QStringLiteral("agent"), agent},
                                   {QStringLiteral("id"), id}};
        }
    }
    const bool changed = accepted != SessionRef_;
    const bool invalidChanged = invalid != RefInvalid_;
    SessionRef_ = accepted;
    RefInvalid_ = invalid;
    if (changed) {
        emit sessionRefChanged();
    }
    // The same ref again does not reopen an ended or failed session; reopen()
    // does.
    if (changed || invalidChanged) {
        applySessionRef();
    }
}

QVariant TerminalItem::sessionRef() const {
    return SessionRef_.isValid() ? SessionRef_ : QVariant::fromValue(nullptr);
}

void TerminalItem::reopen() {
    if (Pane_) {
        Pane_->Reopen();
    }
}

void TerminalItem::takeBack() {
    if (Pane_) {
        Pane_->TakeBack();
        syncSuperseded();
    }
}

void TerminalItem::syncSuperseded() {
    const bool superseded = Pane_ != nullptr && Pane_->Superseded();
    if (superseded != Superseded_) {
        Superseded_ = superseded;
        emit supersededChanged();
    }
}

void TerminalItem::componentComplete() {
    QQuickItem::componentComplete();
    // The engine and the size are known now; a ref set during creation waited
    // for this.
    applySessionRef();
}

void TerminalItem::applySessionRef() {
    if (!isComponentComplete()) {
        return;
    }
    if (RefInvalid_ || !SessionRef_.isValid()) {
        if (Pane_) {
            Pane_->Show(std::nullopt);
        }
        if (RefInvalid_) {
            setStatus(QStringLiteral("failed"),
                      QStringLiteral("not a SessionRef"));
        } else {
            setStatus(QStringLiteral("none"), {});
        }
        return;
    }
    if (!ensurePane()) {
        return;
    }
    if (!GridKnown_) {
        // Opening now would size the PTY 1x1 and the program would see it;
        // updateGridSize applies the ref once the item has a size.
        setStatus(QStringLiteral("none"), {});
        return;
    }
    const QVariantMap ref = SessionRef_.toMap();
    Pane_->Show(SessionKey{ref.value(QStringLiteral("agent")).toString(),
                           ref.value(QStringLiteral("id")).toString()});
}

bool TerminalItem::ensurePane() {
    if (Pane_) {
        return true;
    }
    QQmlEngine* const engine = qmlEngine(this);
    const auto* const singleton =
        engine != nullptr
            ? engine->singletonInstance<RoostSingleton*>("Roost.Api", "Roost")
            : nullptr;
    api::Api* const windowApi =
        singleton != nullptr ? singleton->api() : nullptr;
    if (windowApi == nullptr) {
        setStatus(QStringLiteral("failed"),
                  QStringLiteral("no roostd API in this window"));
        return false;
    }
    auto* const pane = new SessionPane(windowApi->Terminals(), this);
    Pane_ = pane;
    // Before the first Show: a hidden item does not acquire.
    pane->SetVisible(isVisible());
    connect(this, &TerminalItem::input, pane, &SessionPane::SendInput);
    connect(this, &TerminalItem::gridSizeChanged, pane, [this] { sendGrid(); });
    connect(pane, &SessionPane::SessionChanged, this, [this, pane] {
        qCInfo(
            TerminalCategory, "SessionChanged: pane shows %s, session %s",
            qPrintable(pane->Key() ? pane->Key()->Agent + u'/' + pane->Key()->Id
                                   : QStringLiteral("nothing")),
            pane->Session() ? "present" : "none");
        setSession(pane->Session());
        syncSuperseded();
    });
    connect(pane, &SessionPane::Updated, this, [this] {
        // New output may have moved or changed the link under the pointer.
        // Output comes in many batches a frame: the link is looked for once,
        // before the frame, as the rows are drawn once.
        if (LinkModifierHeld_) {
            LinkStale_ = true;
            polish();
        }
        syncEffects(false);
        emit output();
        update();
    });
    connect(pane, &SessionPane::StatusChanged, this, [this, pane] {
        // An invalid ref owns the status ("failed"): the pane's "none" from
        // closing its session must not show in between.
        if (RefInvalid_) {
            return;
        }
        setStatus(statusName(pane->Status()), pane->Message());
        syncSuperseded();
    });
    sendGrid();
    return true;
}

bool TerminalItem::holdsACell() const {
    const auto cell = Renderer_.Metrics();
    // A cell cannot be empty; the max keeps a broken font from making every
    // size hold one.
    return width() >= std::max(cell.Width, 1) &&
           height() >= std::max(cell.Height, 1);
}

void TerminalItem::sendGrid() {
    // A layout that is being rearranged gives the item no size for a moment,
    // or one under a cell: the grid is 1x1 then (the clamp in updateGridSize),
    // and the PTY keeps its size rather than go 1x1 and back, which the
    // program sees and the terminals reflow their text through.
    if (Pane_ && holdsACell()) {
        Pane_->SetGrid(static_cast<quint16>(Columns_),
                       static_cast<quint16>(Rows_));
    }
}

void TerminalItem::setStatus(const QString& status, const QString& message) {
    if (status == Status_ && message == StatusMessage_) {
        return;
    }
    qCInfo(TerminalCategory, "status %s -> %s, message \"%s\"",
           qPrintable(Status_), qPrintable(status), qPrintable(message));
    Status_ = status;
    StatusMessage_ = message;
    emit statusChanged();
}

QFont TerminalItem::font() const { return Renderer_.Font(); }

QString TerminalItem::optionAsAlt() const {
    return OptionAsAltName(KeyOptions_.OptionAsAlt);
}

void TerminalItem::setOptionAsAlt(const QString& mode) {
    const auto parsed = ParseOptionAsAlt(mode);
    if (!parsed) {
        qWarning(
            "TerminalItem: optionAsAlt \"%s\" is not off, left, right or both",
            qPrintable(mode));
        return;
    }
    if (*parsed == KeyOptions_.OptionAsAlt) {
        return;
    }
    KeyOptions_.OptionAsAlt = *parsed;
    if (KeyEncoder_) {
        KeyEncoder_->SetMacosOptionAsAlt(*parsed);
    }
    emit optionAsAltChanged();
}

void TerminalItem::setFont(const QFont& font) {
    if (font == Renderer_.Font()) {
        return;
    }
    const auto before = Renderer_.Metrics();
    Renderer_.SetFont(font);
    emit fontChanged();
    if (Renderer_.Metrics() != before) {
        emit cellSizeChanged();
        updateGridSize();
    }
    update();
}

qreal TerminalItem::cellWidth() const { return Renderer_.Metrics().Width; }

qreal TerminalItem::cellHeight() const { return Renderer_.Metrics().Height; }

int TerminalItem::columns() const { return Columns_; }

int TerminalItem::rows() const { return Rows_; }

void TerminalItem::updateGridSize() {
    const auto cell = Renderer_.Metrics();
    // A cell cannot be empty; the guard keeps a broken font from dividing by
    // zero.
    const auto fit = [](qreal size, int cellSize) {
        const auto cells = cellSize > 0 ? std::floor(size / cellSize) : 1.0;
        return static_cast<int>(
            std::clamp(cells, 1.0, double{VtTerminal::MAX_SIZE}));
    };
    const int columns = fit(width(), cell.Width);
    const int rows = fit(height(), cell.Height);
    if (columns != Columns_ || rows != Rows_) {
        Columns_ = columns;
        Rows_ = rows;
        emit gridSizeChanged();
        // The cells of the link moved, or left the grid.
        if (LinkModifierHeld_) {
            refreshLink(true, true);
        }
    }
    if (!GridKnown_ && holdsACell()) {
        GridKnown_ = true;
        applySessionRef();
    }
}

void TerminalItem::geometryChange(const QRectF& newGeometry,
                                  const QRectF& oldGeometry) {
    QQuickItem::geometryChange(newGeometry, oldGeometry);
    updateGridSize();
}

void TerminalItem::itemChange(ItemChange change, const ItemChangeData& value) {
    QQuickItem::itemChange(change, value);
    if (change == ItemVisibleHasChanged && Pane_) {
        Pane_->SetVisible(value.boolValue);
        syncSuperseded();
    }
    if (change == ItemSceneChange) {
        watchWindow(value.window);
    }
}

void TerminalItem::watchWindow(QQuickWindow* window) {
    // Cmd+Tab away with the modifier held: its release goes to another
    // application, so the link would stay shown. A terminal without the
    // focus shows one too, on a hover with the modifier.
    disconnect(WindowActive_);
    if (window != nullptr) {
        WindowActive_ =
            connect(window, &QWindow::activeChanged, this, [this, window] {
                if (!window->isActive()) {
                    refreshLink(false);
                }
            });
    }
}

void TerminalItem::keyPressEvent(QKeyEvent* event) {
    handleKey(event,
              event->isAutoRepeat() ? EKeyAction::Repeat : EKeyAction::Press);
    // The link modifier pressed with the pointer still over a link.
    refreshLink(holdsLinkModifier(modifiersAfter(*event)));
}

QVariant TerminalItem::inputMethodQuery(Qt::InputMethodQuery query) const {
    switch (query) {
        case Qt::ImEnabled:
            return true;
        case Qt::ImCursorRectangle:
            // shortcut: the whole item, not the cell of the cursor; a
            // candidate window of a CJK method opens at its edge.
            return boundingRect();
        case Qt::ImHints:
            return static_cast<int>(Qt::ImhNoPredictiveText |
                                    Qt::ImhNoAutoUppercase);
        default:
            return QQuickItem::inputMethodQuery(query);
    }
}

void TerminalItem::inputMethodEvent(QInputMethodEvent* event) {
    // The preedit (the accent waiting for a letter) is not shown.
    if (Session_ && !event->commitString().isEmpty()) {
        emitTyped(event->commitString().toUtf8());
        event->accept();
        return;
    }
    QQuickItem::inputMethodEvent(event);
}

void TerminalItem::keyReleaseEvent(QKeyEvent* event) {
    handleKey(event, EKeyAction::Release);
    refreshLink(holdsLinkModifier(modifiersAfter(*event)));
}

void TerminalItem::handleKey(QKeyEvent* event, EKeyAction action) {
    // Not ours: let the event go on, to shortcuts and to focus handling.
    event->ignore();
    if (!Session_) {
        return;
    }
    const auto nativeKey = NativeKeyCode(*event, KeyOptions_.NativeKeys);
    if (IsCopyShortcut(event->key(), event->modifiers(), nativeKey,
                       KeyOptions_)) {
        // Taken even when there is nothing to copy, and never sent on: the
        // key release too, which the kitty protocol could report.
        if (action != EKeyAction::Release) {
            copy();
        }
        event->accept();
        return;
    }
    if (IsPasteShortcut(event->key(), event->modifiers(), nativeKey,
                        KeyOptions_)) {
        // As the copy key: taken, never sent on, and the release too. A held
        // key pastes once, as it runs a command of the table once.
        if (action == EKeyAction::Press) {
            pasteClipboard();
        }
        event->accept();
        return;
    }
    if (!KeyEncoder_) {
        return;
    }
    const auto key =
        MapQtKey(event->key(), event->modifiers(), event->text(), nativeKey,
                 action, KeyOptions_, event->nativeModifiers());
    if (!key) {
        return;
    }
    {
        // Only the sync needs the terminal; the encoder works on its own copy
        // of the modes after it.
        const auto lock = Session_->Lock();
        if (const auto synced = Session_->SyncKeyEncoder(lock, *KeyEncoder_);
            !synced) {
            qWarning("TerminalItem: %s; the key is not sent",
                     qPrintable(synced.error()));
            return;
        }
    }
    const auto bytes = KeyEncoder_->Encode(*key);
    if (!bytes) {
        qWarning("TerminalItem: %s; the key is not sent",
                 qPrintable(bytes.error()));
        return;
    }
    if (bytes->isEmpty()) {
        return;
    }
    event->accept();
    emitTyped(*bytes);
}

void TerminalItem::sendText(const QString& text) {
    if (!Session_ || text.isEmpty()) {
        return;
    }
    // As Ghostty's `text` and `esc` bindings: the view goes to the cursor, and
    // the selection stays (only typed keys clear it, see emitTyped).
    scrollToBottom();
    emit input(text.toUtf8());
}

void TerminalItem::emitTyped(const QByteArray& bytes) {
    // The program is about to see what was typed: show where it is typed,
    // and the selected text is no longer what is there (Ghostty's
    // selection-clear-on-typing).
    if (HasSelection_) {
        runSelection([this](const auto& lock) {
            return Session_->ClearSelection(lock);
        });
    }
    scrollToBottom();
    emit input(bytes);
}

void TerminalItem::scrollToBottom() {
    if (!Session_) {
        return;
    }
    {
        const auto lock = Session_->Lock();
        const auto atBottom = Session_->ViewportAtBottom(lock);
        if (!atBottom) {
            qWarning("TerminalItem: %s; the viewport is not moved",
                     qPrintable(atBottom.error()));
            return;
        }
        if (*atBottom) {
            return;
        }
        if (const auto scrolled = Session_->ScrollViewportToBottom(lock);
            !scrolled) {
            qWarning("TerminalItem: %s; the viewport stays where it is",
                     qPrintable(scrolled.error()));
            return;
        }
    }
    // Other text is under the pointer now: a key typed or a paste made with
    // the modifier held (Cmd+Return).
    if (LinkModifierHeld_) {
        refreshLink(true, true);
    }
    update();
}

void TerminalItem::paste(const QString& text) {
    if (!Session_ || text.isEmpty()) {
        return;
    }
    bool bracketed = false;
    {
        // Only the mode needs the terminal.
        const auto lock = Session_->Lock();
        bracketed = Session_->BracketedPaste(lock);
    }
    const auto bytes = VtTerminal::EncodePaste(text, bracketed);
    if (!bytes) {
        qWarning("TerminalItem: %s; the paste is not sent",
                 qPrintable(bytes.error()));
        return;
    }
    if (!bytes->isEmpty()) {
        scrollToBottom();
        emit input(*bytes);
    }
}

void TerminalItem::pasteClipboard() {
    pasteFrom(QGuiApplication::clipboard()->mimeData(QClipboard::Clipboard),
              true);
}

void TerminalItem::pasteFrom(const QMimeData* data, bool allowImage) {
    if (!Session_ || data == nullptr) {
        return;
    }
    // Copied files come first, as in Ghostty and iTerm2: Finder puts the
    // names of the files on the clipboard as text too, and the path is what
    // the program can use.
    QStringList paths;
    for (const QUrl& url : data->urls()) {
        if (url.isLocalFile()) {
            const QString path = url.toLocalFile();
            if (hasControlCharacter(path)) {
                // Not even the other files: the paste is what the user
                // meant, and half of it is not.
                return;
            }
            paths.append(shellEscape(path));
        }
    }
    if (!paths.isEmpty()) {
        paste(paths.join(u' '));
        return;
    }
    if (data->hasText()) {
        if (const QString text = data->text(); !text.isEmpty()) {
            paste(text);
            return;
        }
    }
    if (allowImage && data->hasImage()) {
        // An image is not text. The programs that take one (Claude Code,
        // Codex) read the clipboard themselves when they get Ctrl+V, so they
        // get the key, encoded as the terminal's modes say.
        const Qt::KeyboardModifiers control = KeyOptions_.SwapControlAndMeta
                                                  ? Qt::MetaModifier
                                                  : Qt::ControlModifier;
        QKeyEvent press(QEvent::KeyPress, Qt::Key_V, control,
                        QStringLiteral("\x16"));
        handleKey(&press, EKeyAction::Press);
        QKeyEvent release(QEvent::KeyRelease, Qt::Key_V, control,
                          QStringLiteral("\x16"));
        handleKey(&release, EKeyAction::Release);
    }
}

MouseGeometry TerminalItem::mouseGeometry() const {
    // The grid is what the program sees; the pixels the cells do not fill
    // are outside it.
    const auto cell = Renderer_.Metrics();
    return {.ScreenWidth = static_cast<quint32>(Columns_ * cell.Width),
            .ScreenHeight = static_cast<quint32>(Rows_ * cell.Height),
            .CellWidth = static_cast<quint32>(cell.Width),
            .CellHeight = static_cast<quint32>(cell.Height)};
}

QByteArray TerminalItem::encodeMouse(const QList<MouseEvent>& events) {
    if (!Session_ || !MouseEncoder_ || events.isEmpty()) {
        return {};
    }
    const auto geometry = mouseGeometry();
    {
        // Only the sync needs the terminal, as for keys.
        const auto lock = Session_->Lock();
        if (const auto synced =
                Session_->SyncMouseEncoder(lock, *MouseEncoder_, geometry);
            !synced) {
            qWarning("TerminalItem: %s; the mouse is not sent",
                     qPrintable(synced.error()));
            return {};
        }
    }
    QByteArray bytes;
    for (const auto& event : events) {
        const auto encoded = MouseEncoder_->Encode(event);
        if (!encoded) {
            qWarning("TerminalItem: %s; the mouse is not sent",
                     qPrintable(encoded.error()));
            return {};
        }
        bytes += *encoded;
    }
    return bytes;
}

bool TerminalItem::reportMouse(EMouseAction action, EMouseButton button,
                               const QPointF& position,
                               Qt::MouseButtons buttons,
                               Qt::KeyboardModifiers modifiers) {
    MouseEvent event;
    event.Action = action;
    event.Button = button;
    event.Mods = MapQtModifiers(modifiers, KeyOptions_);
    event.X = static_cast<float>(position.x());
    event.Y = static_cast<float>(position.y());
    event.AnyButtonPressed =
        buttons != Qt::NoButton || action == EMouseAction::Press;
    const auto bytes = encodeMouse({event});
    if (bytes.isEmpty()) {
        return false;
    }
    emit input(bytes);
    return true;
}

bool TerminalItem::mouseTracked() const {
    if (!Session_) {
        return false;
    }
    const auto lock = Session_->Lock();
    const auto modes = Session_->ReadWheelModes(lock);
    if (!modes) {
        qWarning(
            "TerminalItem: %s; the program is taken as not tracking the "
            "mouse",
            qPrintable(modes.error()));
        return false;
    }
    return modes->MouseTracking;
}

void TerminalItem::mousePressEvent(QMouseEvent* event) {
    forceActiveFocus(Qt::MouseFocusReason);
    LastPointer_ = event->position();
    // Taking the press is what gets us the moves and the release of a drag;
    // a press nobody asked for stays with whoever is under us.
    if (!Session_) {
        event->ignore();
        return;
    }
    // A link with the modifier held is the item's to open, whoever has the
    // mouse, as in Ghostty, iTerm2 and kitty. It opens on the release.
    if (event->button() == Qt::LeftButton &&
        holdsLinkModifier(event->modifiers())) {
        if (const auto link = linkAt(event->position())) {
            PressedLink_ = link->Uri;
            event->accept();
            return;
        }
    }
    // A program that tracks the mouse owns it, but Shift takes it back for
    // selecting, and the press is then not reported (Ghostty's
    // mouse-shift-capture = false).
    if (mouseTracked() && !event->modifiers().testFlag(Qt::ShiftModifier)) {
        // What the program does with the mouse is its own: no selection
        // stays, as in Ghostty.
        endDrag();
        runSelection([this](const auto& lock) {
            if (const auto reset = Session_->ResetSelectionGesture(lock);
                !reset) {
                return reset;
            }
            return Session_->ClearSelection(lock);
        });
        event->setAccepted(reportMouse(
            EMouseAction::Press, MapQtMouseButton(event->button()),
            event->position(), event->buttons(), event->modifiers()));
        return;
    }
    if (event->button() == Qt::LeftButton) {
        startSelection(event);
    } else if (event->button() == Qt::MiddleButton &&
               (SelectionForTest_ != nullptr ||
                QGuiApplication::clipboard()->supportsSelection())) {
        // The selection clipboard (Linux, where the finished selection goes,
        // see finishSelection) pastes on the middle button; macOS has none.
        // The press is ours, so is what follows of the button: the program
        // gets neither the motions nor the release of a press it never saw.
        MiddlePasted_ = true;
        pasteFrom(
            SelectionForTest_ != nullptr
                ? SelectionForTest_
                : QGuiApplication::clipboard()->mimeData(QClipboard::Selection),
            false);
        event->accept();
    } else {
        event->ignore();
    }
}

void TerminalItem::mouseReleaseEvent(QMouseEvent* event) {
    LastPointer_ = event->position();
    if (MiddlePasted_ && event->button() == Qt::MiddleButton) {
        MiddlePasted_ = false;
        event->accept();
        return;
    }
    // The link opens if the button is let go over it; elsewhere the click is
    // given up, as a button's is.
    if (PressedLink_ && event->button() == Qt::LeftButton) {
        const QString pressed = *std::exchange(PressedLink_, std::nullopt);
        if (const auto link = linkAt(event->position());
            link && link->Uri == pressed) {
            openLink(pressed);
        }
        event->accept();
        return;
    }
    // A press that began a selection ends it, and is not reported, as it
    // never was.
    if (Selecting_ && event->button() == Qt::LeftButton) {
        finishSelection(event);
        return;
    }
    event->setAccepted(
        reportMouse(EMouseAction::Release, MapQtMouseButton(event->button()),
                    event->position(), event->buttons(), event->modifiers()));
}

void TerminalItem::mouseMoveEvent(QMouseEvent* event) {
    LastPointer_ = event->position();
    if (MiddlePasted_ && event->buttons().testFlag(Qt::MiddleButton)) {
        event->accept();
        return;
    }
    if (PressedLink_ && event->buttons().testFlag(Qt::LeftButton)) {
        event->accept();
        return;
    }
    if (Selecting_ && event->buttons().testFlag(Qt::LeftButton)) {
        dragSelection(event);
        return;
    }
    event->setAccepted(
        reportMouse(EMouseAction::Motion, heldButton(event->buttons()),
                    event->position(), event->buttons(), event->modifiers()));
}

void TerminalItem::mouseUngrabEvent() {
    MiddlePasted_ = false;
    PressedLink_.reset();
    endDrag();
}

void TerminalItem::endDrag() {
    Selecting_ = false;
    AutoscrollTimer_.stop();
}

void TerminalItem::startSelection(QMouseEvent* event) {
    const auto geometry = mouseGeometry();
    const VtTerminal::SelectionPointer pointer{.X = event->position().x(),
                                               .Y = event->position().y()};
    // The repeat interval is the platform's double click time.
    using namespace std::chrono;
    const VtTerminal::SelectionClick click{
        .TimeNs = static_cast<quint64>(
            duration_cast<nanoseconds>(steady_clock::now().time_since_epoch())
                .count()),
        .RepeatIntervalNs = static_cast<quint64>(
            duration_cast<nanoseconds>(
                milliseconds(
                    QGuiApplication::styleHints()->mouseDoubleClickInterval()))
                .count())};
    Selecting_ = true;
    runSelection([&](const auto& lock) {
        return Session_->SelectionPress(lock, pointer, geometry, click);
    });
    event->accept();
}

void TerminalItem::dragSelection(QMouseEvent* event) {
    const auto geometry = mouseGeometry();
    const VtTerminal::SelectionPointer pointer{.X = event->position().x(),
                                               .Y = event->position().y()};
    runSelection([&](const auto& lock) {
        return Session_->SelectionDrag(lock, pointer, geometry);
    });
    event->accept();
}

void TerminalItem::finishSelection(QMouseEvent* event) {
    const auto geometry = mouseGeometry();
    const VtTerminal::SelectionPointer pointer{.X = event->position().x(),
                                               .Y = event->position().y()};
    Selecting_ = false;
    QString selected;
    runSelection([&](const auto& lock) -> std::expected<void, QString> {
        if (const auto released =
                Session_->SelectionRelease(lock, pointer, geometry);
            !released) {
            return released;
        }
#ifdef Q_OS_LINUX
        // Ghostty's copy-on-select defaults to primary on Linux: the finished
        // selection goes to the selection clipboard, not the system one. On
        // macOS the default is none.
        if (QGuiApplication::clipboard()->supportsSelection()) {
            auto text = Session_->SelectedText(lock);
            if (!text) {
                return std::unexpected(text.error());
            }
            selected = std::move(*text);
        }
#endif
        return {};
    });
    if (!selected.isEmpty()) {
        QGuiApplication::clipboard()->setText(selected, QClipboard::Selection);
    }
    event->accept();
}

void TerminalItem::runSelection(const SelectionStep& step) {
    if (!Session_) {
        return;
    }
    bool selected = false;
    auto autoscroll = VtTerminal::ESelectionAutoscroll::None;
    {
        const auto lock = Session_->Lock();
        if (const auto done = step(lock); !done) {
            qWarning(
                "TerminalItem: %s; the selection stops here and may be "
                "partly changed",
                qPrintable(done.error()));
        }
        selected = Session_->HasSelection(lock).value_or(false);
        autoscroll = Session_->SelectionAutoscroll(lock).value_or(
            VtTerminal::ESelectionAutoscroll::None);
    }
    const bool scrolling =
        Selecting_ && autoscroll != VtTerminal::ESelectionAutoscroll::None;
    if (scrolling && !AutoscrollTimer_.isActive()) {
        AutoscrollTimer_.start();
    } else if (!scrolling) {
        AutoscrollTimer_.stop();
    }
    if (selected != HasSelection_) {
        HasSelection_ = selected;
        emit hasSelectionChanged();
    }
    update();
}

void TerminalItem::autoscrollTick() {
    const auto geometry = mouseGeometry();
    const VtTerminal::SelectionPointer pointer{.X = LastPointer_.x(),
                                               .Y = LastPointer_.y()};
    runSelection([&](const auto& lock) {
        return Session_->SelectionAutoscrollTick(lock, pointer, geometry);
    });
}

void TerminalItem::syncHasSelection() {
    bool selected = false;
    if (Session_) {
        const auto lock = Session_->Lock();
        selected = Session_->HasSelection(lock).value_or(false);
    }
    if (selected != HasSelection_) {
        HasSelection_ = selected;
        emit hasSelectionChanged();
    }
}

void TerminalItem::syncEffects(bool shown) {
    QString title;
    QString directory;
    quint64 bells = 0;
    if (Session_) {
        const auto lock = Session_->Lock();
        title = Session_->Title(lock);
        const QString raw = Session_->WorkingDirectory(lock);
        // OSC 7 is a file:// URL; OSC 9 and OSC 1337 give a bare path.
        // The host is dropped: shells put their own name there, and Qt would
        // turn a foreign one into a //host/ path.
        const QUrl url(raw);
        directory = raw.startsWith(u'/') ? raw
                    : url.isLocalFile()  ? url.path()
                                         : QString();
        // `file:rel` is a local file for Qt, but not an absolute path.
        if (!directory.startsWith(u'/')) {
            directory.clear();
        }
        bells = Session_->BellCount(lock);
    }
    if (title != Title_) {
        Title_ = title;
        emit titleChanged();
    }
    if (directory != WorkingDirectory_) {
        WorkingDirectory_ = directory;
        emit workingDirectoryChanged();
    }
    const bool rang = !shown && bells > BellsSeen_;
    BellsSeen_ = bells;
    if (rang) {
        emit bell();
    }
}

bool TerminalItem::hasSelection() const { return HasSelection_; }

void TerminalItem::copy() {
    if (!Session_) {
        return;
    }
    std::expected<QString, QString> text;
    {
        const auto lock = Session_->Lock();
        text = Session_->SelectedText(lock);
    }
    if (!text) {
        qWarning("TerminalItem: %s; nothing is copied",
                 qPrintable(text.error()));
        return;
    }
    if (!text->isEmpty()) {
        QGuiApplication::clipboard()->setText(*text);
    }
}

void TerminalItem::hoverEnterEvent(QHoverEvent* event) {
    QQuickItem::hoverEnterEvent(event);
    Hovering_ = true;
    HoverPosition_ = event->position();
    refreshLink(holdsLinkModifier(event->modifiers()));
}

void TerminalItem::hoverMoveEvent(QHoverEvent* event) {
    Hovering_ = true;
    HoverPosition_ = event->position();
    refreshLink(holdsLinkModifier(event->modifiers()));
    reportMouse(EMouseAction::Motion, EMouseButton::None, event->position(),
                Qt::NoButton, event->modifiers());
}

void TerminalItem::hoverLeaveEvent(QHoverEvent* event) {
    QQuickItem::hoverLeaveEvent(event);
    Hovering_ = false;
    refreshLink(holdsLinkModifier(event->modifiers()));
}

std::optional<QPoint> TerminalItem::cellAt(const QPointF& position) const {
    const auto cell = Renderer_.Metrics();
    if (cell.Width <= 0 || cell.Height <= 0 || position.x() < 0 ||
        position.y() < 0) {
        return std::nullopt;
    }
    const auto column = static_cast<int>(position.x() / cell.Width);
    const auto row = static_cast<int>(position.y() / cell.Height);
    if (column >= Columns_ || row >= Rows_) {
        return std::nullopt;
    }
    return QPoint(column, row);
}

std::optional<VtTerminal::Link> TerminalItem::linkAt(
    const QPointF& position) const {
    const auto cell = cellAt(position);
    if (!Session_ || !cell) {
        return std::nullopt;
    }
    std::expected<std::optional<VtTerminal::Link>, QString> link;
    ++LinkLookups_;
    {
        const auto lock = Session_->Lock();
        link = Session_->LinkAt(lock, static_cast<quint16>(cell->x()),
                                static_cast<quint16>(cell->y()));
    }
    if (!link) {
        qWarning("TerminalItem: %s; no link is taken under the pointer",
                 qPrintable(link.error()));
        return std::nullopt;
    }
    return *link;
}

void TerminalItem::refreshLink(bool held, bool force) {
    const auto cell = Hovering_ && held ? cellAt(HoverPosition_) : std::nullopt;
    if (!force && held == LinkModifierHeld_ && cell == LinkCell_) {
        return;
    }
    const QRectF before = hoveredLinkCell();
    LinkModifierHeld_ = held;
    LinkCell_ = cell;
    showLink(cell ? linkAt(HoverPosition_) : std::nullopt);
    if (hoveredLinkCell() != before) {
        emit hoveredLinkCellChanged();
    }
}

QRectF TerminalItem::hoveredLinkCell() const {
    if (!Link_ || !LinkCell_) {
        return {};
    }
    const auto cell = Renderer_.Metrics();
    return {static_cast<qreal>(LinkCell_->x()) * cell.Width,
            static_cast<qreal>(LinkCell_->y()) * cell.Height,
            static_cast<qreal>(cell.Width), static_cast<qreal>(cell.Height)};
}

void TerminalItem::showLink(std::optional<VtTerminal::Link> link) {
    if (link == Link_) {
        return;
    }
    const QString before = hoveredLink();
    Link_ = std::move(link);
    Renderer_.SetLink(Link_ ? Link_->Spans : QList<VtTerminal::LinkSpan>());
    if (Link_) {
        setCursor(Qt::PointingHandCursor);
    } else {
        unsetCursor();
    }
    if (hoveredLink() != before) {
        emit hoveredLinkChanged();
    }
    update();
}

QString TerminalItem::hoveredLink() const {
    return Link_ ? shownUri(Link_->Uri) : QString();
}

void TerminalItem::updatePolish() {
    QQuickItem::updatePolish();
    if (std::exchange(LinkStale_, false) && LinkModifierHeld_) {
        refreshLink(true, true);
    }
}

void TerminalItem::focusOutEvent(QFocusEvent* event) {
    QQuickItem::focusOutEvent(event);
    refreshLink(false);
}

void TerminalItem::openLink(const QString& uri) {
    const QUrl url(uri);
    const QString scheme = url.scheme().toLower();
    if (!url.isValid() || !opensScheme(scheme)) {
        // The log keeps no terminal output, so not the URI: its scheme says
        // why, if it is one, and not whatever text came before a colon.
        static const QRegularExpression SCHEME(
            QStringLiteral(R"(^[a-z][a-z0-9+.-]*$)"));
        if (SCHEME.match(scheme).hasMatch()) {
            qCWarning(TerminalCategory,
                      "a link with the scheme \"%s\" was clicked; it is "
                      "ignored, only http, https and mailto links open",
                      qPrintable(scheme));
        } else {
            qCWarning(TerminalCategory,
                      "a link with an invalid scheme was clicked; it is "
                      "ignored, only http, https and mailto links open");
        }
        return;
    }
    const bool opened = UrlOpenerForTest_ ? UrlOpenerForTest_(url)
                                          : QDesktopServices::openUrl(url);
    if (!opened) {
        qCWarning(TerminalCategory,
                  "the system did not open a %s link; nothing is opened",
                  qPrintable(scheme));
    }
}

void TerminalItem::wheelEvent(QWheelEvent* event) {
    event->ignore();
    if (!Session_ || !MouseEncoder_) {
        return;
    }
    const auto cell = Renderer_.Metrics();
    // A trackpad says pixels, a wheel says notches; both become pixels, and
    // rows once they add up to one. Like Ghostty, the remainder survives the
    // start of a gesture. A notch sideways is one report, not three: Ghostty
    // sends the rounded notch count as it is.
    qreal dx = 0;
    qreal dy = 0;
    if (!event->pixelDelta().isNull()) {
        dx = event->pixelDelta().x();
        dy = event->pixelDelta().y();
    } else {
        dx = event->angleDelta().x() / UNITS_PER_NOTCH * cell.Width;
        dy = event->angleDelta().y() / UNITS_PER_NOTCH * ROWS_PER_NOTCH *
             cell.Height;
    }
    // Positive: up, and Qt's positive x, which Ghostty reports as button 6.
    const int up = takeWhole(PendingWheelY_, dy, cell.Height);
    const int across = takeWhole(PendingWheelX_, dx, cell.Width);
    event->accept();
    if (up == 0 && across == 0) {
        return;
    }

    const auto geometry = mouseGeometry();
    VtTerminal::WheelModes modes;
    bool scrolled = false;
    {
        const auto lock = Session_->Lock();
        const auto read = Session_->ReadWheelModes(lock);
        if (!read) {
            qWarning("TerminalItem: %s; the wheel is not handled",
                     qPrintable(read.error()));
            return;
        }
        modes = *read;
        const bool arrows = !modes.MouseTracking && modes.AlternateScreen &&
                            modes.AlternateScroll;
        std::expected<void, QString> synced;
        if (modes.MouseTracking) {
            // The wheel goes to the program: the selection (made with Shift)
            // goes, as in Ghostty.
            synced = Session_->ClearSelection(lock);
            if (synced) {
                synced =
                    Session_->SyncMouseEncoder(lock, *MouseEncoder_, geometry);
            }
        } else if (arrows) {
            // Fixed bytes, nothing to sync; the arrows are typing.
            if (up != 0) {
                synced = Session_->ClearSelection(lock);
            }
        } else if (up != 0) {
            // Nothing is tracking, and the alternate screen does not turn the
            // wheel into keys: the user looks through the scrollback. Only
            // the vertical wheel does; the viewport has no sideways.
            synced = Session_->ScrollViewport(lock, -static_cast<qint64>(up));
            scrolled = synced.has_value();
        }
        if (!synced) {
            qWarning("TerminalItem: %s; the wheel is not handled",
                     qPrintable(synced.error()));
            return;
        }
    }
    // Whatever the wheel did to the selection, QML and the frame hear of it.
    syncHasSelection();
    update();
    if (scrolled) {
        // Other text is under the pointer now.
        if (LinkModifierHeld_) {
            refreshLink(true, true);
        }
        return;
    }

    QByteArray bytes;
    const auto append =
        [&bytes](const std::expected<QByteArray, QString>& piece) {
            if (!piece) {
                qWarning("TerminalItem: %s; the wheel is not sent",
                         qPrintable(piece.error()));
                return false;
            }
            bytes += *piece;
            return true;
        };
    if (modes.MouseTracking) {
        MouseEvent report;
        report.Action = EMouseAction::Press;
        report.Mods = MapQtModifiers(event->modifiers(), KeyOptions_);
        report.X = static_cast<float>(event->position().x());
        report.Y = static_cast<float>(event->position().y());
        // A wheel is a press, so one outside the grid is reported in the
        // motion modes only while a button is held.
        report.AnyButtonPressed = event->buttons() != Qt::NoButton;
        const auto send = [&](EMouseButton button, int count) {
            report.Button = button;
            for (int i = 0; i < count; ++i) {
                if (!append(MouseEncoder_->Encode(report))) {
                    return;
                }
            }
        };
        send(up > 0 ? EMouseButton::WheelUp : EMouseButton::WheelDown,
             std::abs(up));
        send(across > 0 ? EMouseButton::WheelLeft : EMouseButton::WheelRight,
             std::abs(across));
    } else if (modes.AlternateScreen && modes.AlternateScroll && up != 0) {
        // Ghostty's fixed bytes, never the kitty form of the key: the program
        // asked for the wheel as arrows, not for key events.
        const char* key = nullptr;
        if (modes.CursorKeysApplication) {
            key = up > 0 ? "\x1bOA" : "\x1bOB";
        } else {
            key = up > 0 ? "\x1b[A" : "\x1b[B";
        }
        for (int i = 0; i < std::abs(up); ++i) {
            bytes += key;
        }
    }
    if (!bytes.isEmpty()) {
        emit input(bytes);
    }
}

int TerminalItem::rowsRebuilt() const { return Renderer_.RowsRebuilt(); }

QSGNode* TerminalItem::updatePaintNode(QSGNode* oldNode, UpdatePaintNodeData*) {
    if (!Session_ || window() == nullptr) {
        // The scene graph forgets oldNode when null comes back but leaves it
        // in the tree, drawn on, under the next node: delete it here.
        delete oldNode;
        return nullptr;
    }
    if (PaintLogPending_) {
        PaintLogPending_ = false;
        qCDebug(TerminalCategory, "first paint of %s",
                qPrintable(LoggedSession_));
    }
    // The node is a background and the grid the renderer draws: the item fits
    // whole cells, and what is left (below and to the right of the grid) has
    // the default background of the terminal, not what lies under the item.
    // The grid stays in the tree from frame to frame: taking it out and
    // putting it back marks the whole subtree as removed and added, and the
    // batch renderer registers every row again, on a frame that changed
    // nothing too.
    QSGNode* node = oldNode;
    QSGNode* grid = node != nullptr ? node->lastChild() : nullptr;
    QSGNode* drawn = Renderer_.Update(*window(), *Session_, grid);
    if (drawn == nullptr) {
        // Nothing to show: the renderer has deleted the grid.
        delete oldNode;
        return nullptr;
    }
    QSGRectangleNode* background = nullptr;
    if (node == nullptr) {
        node = new QSGNode;
        background = window()->createRectangleNode();
        node->appendChildNode(background);
    } else {
        background = static_cast<QSGRectangleNode*>(node->firstChild());
    }
    if (drawn != grid) {
        // The first frame, or the renderer made another grid (its old one,
        // given back to it, is deleted by it, and is still the child here).
        if (grid != nullptr) {
            node->removeChildNode(grid);
        }
        node->appendChildNode(drawn);
    }
    const auto fill = Session_->RenderState().DefaultBackground();
    const QColor color(fill.R, fill.G, fill.B);
    if (background->color() != color) {
        background->setColor(color);
    }
    if (background->rect() != boundingRect()) {
        background->setRect(boundingRect());
    }
    // The terminal drops a selection when its text is erased; the GUI thread
    // finds out from here.
    if (Session_->SelectionAtLastRender() != HasSelection_) {
        QMetaObject::invokeMethod(this, &TerminalItem::syncHasSelection,
                                  Qt::QueuedConnection);
    }
    return node;
}

}  // namespace roost
