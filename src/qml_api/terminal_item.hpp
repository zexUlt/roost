#pragma once

#include <QtQml/qqmlregistration.h>
#include <QFont>
#include <QList>
#include <QPoint>
#include <QPointer>
#include <QQuickItem>
#include <QRectF>
#include <QString>
#include <QTimer>
#include <QUrl>
#include <QVariant>

#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <utility>

#include "core/vt_key_encoder.hpp"
#include "core/vt_mouse_encoder.hpp"
#include "terminal/qt_key_mapping.hpp"
#include "terminal/renderer.hpp"
#include "terminal/session_pane.hpp"
#include "terminal/terminal_session.hpp"

class QMimeData;

namespace roost {

// Shows one TerminalSession. It holds no logic of its own: the drawing is the
// Renderer's (design.md §3, ADR 011). Whoever owns the session calls update()
// when it has new output.
//
// Input leaves through `input` as the bytes for the program, and goes nowhere
// else: not into the local terminal, whose copy of the screen is changed only
// by the output the PTY echoes back (design.md §3). The owner connects `input`
// to the session's channel.
//
// The mouse goes out the same way: when the program tracks it (DECSET 9,
// 1000, 1002, 1003), clicks, drags, motion and the wheel become the reports
// it asked for. When it does not, the wheel scrolls the viewport through the
// scrollback (primary screen) or types cursor keys (alternate screen with
// alternate scroll, mode 1007), as Ghostty does.
// Typing and pasting scroll the viewport back to the bottom.
//
// Selecting is Ghostty's too. A left press and drag select by cell, a double
// click a word, a triple click a line, when the program does not track the
// mouse, or when Shift is held while it does (Shift is then not reported). A
// click without a drag clears the selection. A drag past the top or bottom
// edge scrolls the viewport on a 15 ms timer, a row a tick. The selection is
// the terminal's, so it follows the text through output and scrollback.
// Command+C (macOS) or Ctrl+Shift+C copies it as plain text, with wrapped
// lines joined, and sends nothing to the program; with no selection they do
// nothing. A key that sends bytes clears the selection, and so does a wheel
// that goes to the program (reports while it tracks the mouse, arrow keys on
// the alternate screen); scrolling the scrollback keeps it. A drag that loses
// the mouse grab ends where it is. On Linux, as in
// Ghostty, a finished selection also goes to the selection clipboard
// (copy-on-select = primary); on macOS it does not. A click takes the focus.
//
// Links (design.md §3, "Ссылки"): while the link modifier is held (Command on
// macOS, Control on Linux; Qt calls both Qt::ControlModifier), the link under
// the pointer, an OSC 8 hyperlink or an http(s) URL in the text, is
// underlined, the pointer is a pointing hand, and `hoveredLink` holds its URI
// for a tooltip. New output looks for the link again once per frame (the
// polish of the item), a wheel scroll, a jump to the bottom and a new grid at
// once. Losing the focus or the active window drops it, as if the modifier
// were let go. A left click with the modifier on a link opens it when
// released over the same link: through QDesktopServices, and only for http,
// https and mailto; another scheme is logged and ignored. Such a press is
// the item's, even while the program tracks the mouse: neither it, nor its
// motions, nor its release are reported, and it selects nothing. A click
// with the modifier where there is no link does what it did without links.
//
// The `session` property shows a session of roostd in the item: a SessionRef,
// {agent, id}, or null. The item shows the session through the window's warm
// terminals (SessionPane over the singleton Roost's Api), at its own grid, and
// follows the size, the input and the output. It does not open before the item
// has a size (status "none" until then), so the program never sees a 1x1
// terminal. The same ref again does nothing; reopen() is the way to open an
// ended session. A session keeps its channel when the item shows another one or
// null: it stays warm in the window until roostd closes it, and showing it
// again is one switch, with no open. `status` tells how it stands. "none" is
// no session; "opening" is a cold open in flight, with the screen cleared (a
// warm session goes straight to "open"); "open"; "ended" is a session that
// ended by itself, its last screen kept, and "failed" is an open that was
// refused or a `session` that is no SessionRef, each with `statusMessage` for
// the reason; "disconnected" is a lost connection, the last screen kept, and
// the window opens the shown session again when it is reconnected. reopen()
// opens an ended, failed or disconnected session anew. Without the API of a
// window (no singleton, or no Api set in it) the status is "failed".
//
// The item does not resize the session either. It says how many columns and
// rows fit (`gridSizeChanged`), and the owner sends session.resize, which
// resizes the local terminal as well.
class TerminalItem : public QQuickItem {
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(QFont font READ font WRITE setFont NOTIFY fontChanged)
    // Which Option keys act as Alt on macOS: "off", "left", "right" or "both"
    // (settings.macosOptionAsAlt). Another value is refused with a warning.
    // No effect elsewhere.
    Q_PROPERTY(QString optionAsAlt READ optionAsAlt WRITE setOptionAsAlt NOTIFY
                   optionAsAltChanged)
    Q_PROPERTY(qreal cellWidth READ cellWidth NOTIFY cellSizeChanged)
    Q_PROPERTY(qreal cellHeight READ cellHeight NOTIFY cellSizeChanged)
    // Whole cells that fit in the item: at least 1, at most
    // VtTerminal::MAX_SIZE, the bound the terminal accepts.
    Q_PROPERTY(int columns READ columns NOTIFY gridSizeChanged)
    Q_PROPERTY(int rows READ rows NOTIFY gridSizeChanged)
    Q_PROPERTY(bool hasSelection READ hasSelection NOTIFY hasSelectionChanged)
    // The title the program set (OSC 0, OSC 2); empty when none.
    Q_PROPERTY(QString title READ title NOTIFY titleChanged)
    // The directory the program reported (OSC 7, a file:// URL) as a local
    // path; empty when none or not a local path.
    Q_PROPERTY(QString workingDirectory READ workingDirectory NOTIFY
                   workingDirectoryChanged)
    // A SessionRef, {agent, id}, or null. Reads back as the ref that was
    // accepted (null for an invalid one).
    Q_PROPERTY(QVariant session READ sessionRef WRITE setSessionRef NOTIFY
                   sessionRefChanged)
    // "none", "opening", "open", "ended", "failed" or "disconnected".
    Q_PROPERTY(QString status READ status NOTIFY statusChanged)
    Q_PROPERTY(QString statusMessage READ statusMessage NOTIFY statusChanged)
    // Another panel took the session this one shows over: the status is "none"
    // until takeBack(). Two terminals can be linked to one session, the later
    // one shows it.
    Q_PROPERTY(bool superseded READ superseded NOTIFY supersededChanged)
    // The URI of the link under the pointer while the link modifier is held;
    // empty otherwise. For OSC 8 it may differ from the text shown. Fully
    // encoded (QUrl::FullyEncoded: punycode host, %-escapes), so that a
    // space, a bidi control or a look-alike letter shows as what it is.
    Q_PROPERTY(QString hoveredLink READ hoveredLink NOTIFY hoveredLinkChanged)
    // The cell under the pointer while `hoveredLink` is set, in the item's
    // coordinates; empty otherwise. A tooltip keeps off it.
    Q_PROPERTY(QRectF hoveredLinkCell READ hoveredLinkCell NOTIFY
                   hoveredLinkCellChanged)

public:
    explicit TerminalItem(QQuickItem* parent = nullptr);

    QVariant inputMethodQuery(Qt::InputMethodQuery query) const override;

    // From C++ only. The item shares the session; null shows nothing. For a
    // session that C++ owns (SingleSession). Do not mix it with the `session`
    // property, whose pane sets and clears the shared session on its own.
    void setSession(std::shared_ptr<TerminalSession> session);

    QFont font() const;
    void setFont(const QFont& font);
    QString optionAsAlt() const;
    void setOptionAsAlt(const QString& mode);
    qreal cellWidth() const;
    qreal cellHeight() const;
    int columns() const;
    int rows() const;

    // Text the user pastes, as the bytes for the program: wrapped in
    // bracketed paste markers if the terminal asked for them. Nothing is
    // emitted for an empty text or without a session.
    Q_INVOKABLE void paste(const QString& text);
    // Pastes what the system clipboard holds: copied files as their paths,
    // else the text, else, for an image, the Ctrl+V key (the program reads
    // the image itself). Nothing for an empty clipboard, and nothing at all
    // if a file has a control character in its name (see shellEscape).
    Q_INVOKABLE void pasteClipboard();
    // For tests: stands in for the selection clipboard on a platform that has
    // none (the middle button pastes it). Not owned; null takes it away.
    void setSelectionClipboardForTest(const QMimeData* data) {
        SelectionForTest_ = data;
    }
    // For tests, which must not start a browser: gets the URL of a link that
    // would open, and says whether it opened. Empty: QDesktopServices.
    void setUrlOpenerForTest(std::function<bool(const QUrl&)> opener) {
        UrlOpenerForTest_ = std::move(opener);
    }
    QString hoveredLink() const;
    QRectF hoveredLinkCell() const;

    QVariant sessionRef() const;
    void setSessionRef(const QVariant& ref);
    QString status() const { return Status_; }
    QString statusMessage() const { return StatusMessage_; }
    // Opens the session again if it is ended, failed or disconnected.
    Q_INVOKABLE void reopen();
    bool superseded() const { return Superseded_; }
    // Shows the session here again if another panel took it over.
    Q_INVOKABLE void takeBack();

    bool hasSelection() const;
    QString title() const { return Title_; }
    QString workingDirectory() const { return WorkingDirectory_; }
    // Puts the selected text on the system clipboard; nothing is copied, and
    // the clipboard stays as it was, without a selection.
    Q_INVOKABLE void copy();

    // How many rows the last frame rebuilt; for tests and the benchmark.
    int rowsRebuilt() const;
    // How many times the item has looked for a link in the terminal; for
    // tests.
    int linkLookups() const { return LinkLookups_; }

    // Text the program receives as typed: the terminal's text-editing keys of
    // macOS (the commands terminal.lineStart and the like) send control codes
    // and ESC-prefixed letters this way. No encoding by the terminal's modes;
    // nothing is emitted for an empty text or without a session. The view
    // goes to the cursor; the selection is not cleared, unlike a typed key.
    Q_INVOKABLE void sendText(const QString& text);

signals:
    void fontChanged();
    void optionAsAltChanged();
    void cellSizeChanged();
    void gridSizeChanged();
    void hasSelectionChanged();
    void titleChanged();
    void workingDirectoryChanged();
    // The program rang the bell (BEL). Bells that come together may give one
    // signal; one the session rang before it was shown gives none.
    void bell();
    // The session wrote output (once for a batch), shown or not: a window
    // that keeps the item out of sight tells by it that there is news.
    void output();
    void sessionRefChanged();
    // status or statusMessage changed.
    void statusChanged();
    void supersededChanged();
    void hoveredLinkChanged();
    void hoveredLinkCellChanged();
    // Bytes to write to the program.
    void input(const QByteArray& bytes);

protected:
    void componentComplete() override;
    void keyPressEvent(QKeyEvent* event) override;
    void keyReleaseEvent(QKeyEvent* event) override;
    // Dead keys and composed input (Option+E, then E: é): the platform's input
    // method gets the keys the item does not take and commits the result.
    // Preedit is not shown.
    void inputMethodEvent(QInputMethodEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    // The grab is gone (window, popup or scene took it) with no release: the
    // drag is over, and what it selected stays.
    void mouseUngrabEvent() override;
    void hoverEnterEvent(QHoverEvent* event) override;
    void hoverMoveEvent(QHoverEvent* event) override;
    void hoverLeaveEvent(QHoverEvent* event) override;
    // The key of the link modifier goes elsewhere: the link is dropped.
    void focusOutEvent(QFocusEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    // Looks for the link again after new output, once a frame.
    void updatePolish() override;
    void geometryChange(const QRectF& newGeometry,
                        const QRectF& oldGeometry) override;
    // A hidden item (a page of tabs that is not shown) does not hold its
    // session: it takes it when it is shown.
    void itemChange(ItemChange change, const ItemChangeData& value) override;
    QSGNode* updatePaintNode(QSGNode* oldNode, UpdatePaintNodeData*) override;

private:
    void handleKey(QKeyEvent* event, EKeyAction action);
    // Pastes the contents of a clipboard; an image only if `allowImage`.
    void pasteFrom(const QMimeData* data, bool allowImage);
    // Whether the program tracks the mouse now.
    bool mouseTracked() const;
    using SelectionStep = std::function<std::expected<void, QString>(
        const TerminalSession::Locked&)>;
    // Runs a step on the selection under one lock, then learns what it did:
    // whether there is a selection, whether the drag wants the viewport to
    // scroll (the timer follows), and asks for a frame.
    void runSelection(const SelectionStep& step);
    void autoscrollTick();
    // The drag stops: no more selection steps and no autoscroll. The
    // selection made so far stays.
    void endDrag();
    // Reads whether the terminal has a selection and tells QML if it changed.
    void syncHasSelection();
    // Reads the title, the directory and the bell count of the session under
    // a short lock, on the GUI thread: the IO thread writes the output, and
    // the pane's Updated brings us here. `shown` is a session just taken: its
    // old bells are not rung again.
    void syncEffects(bool shown);
    // The left button press, its drag and its release, as selecting.
    void startSelection(QMouseEvent* event);
    void finishSelection(QMouseEvent* event);
    void dragSelection(QMouseEvent* event);
    MouseGeometry mouseGeometry() const;
    // The reports for these events, from one sync of the encoder under a
    // short lock; empty if the terminal does not track the mouse.
    QByteArray encodeMouse(const QList<MouseEvent>& events);
    // One press, release or motion; true if it was reported.
    bool reportMouse(EMouseAction action, EMouseButton button,
                     const QPointF& position, Qt::MouseButtons buttons,
                     Qt::KeyboardModifiers modifiers);
    // Scrolls the viewport to the bottom if it is not there, and asks for a
    // frame.
    void scrollToBottom();
    // The cell of the grid at a position of the item; empty outside the grid.
    std::optional<QPoint> cellAt(const QPointF& position) const;
    // The link at a position of the item; empty outside the grid or without
    // a session.
    std::optional<VtTerminal::Link> linkAt(const QPointF& position) const;
    // Finds the link under the pointer again, if the pointer is over the item
    // and the link modifier is `held`; else there is none. `force` reads the
    // terminal even when neither the cell nor the modifier changed (new
    // output).
    void refreshLink(bool held, bool force = false);
    // Underlines the link, sets the pointer and `hoveredLink`.
    void showLink(std::optional<VtTerminal::Link> link);
    // Drops the link whenever `window` stops being the active window.
    void watchWindow(QQuickWindow* window);
    // Opens the link if its scheme is one that opens; logs it otherwise.
    void openLink(const QString& uri);
    // What the program is about to see as typed: the selection is cleared,
    // the view goes to the cursor, and the bytes leave through `input`.
    void emitTyped(const QByteArray& bytes);
    // Shows SessionRef_ in the pane, making the pane on the first session.
    void applySessionRef();
    // Makes the pane and wires it to the item and the Api; false (and the
    // status "failed") if the window has no API.
    bool ensurePane();
    void setStatus(const QString& status, const QString& message);
    // Reads `superseded` from the pane.
    void syncSuperseded();
    // "agent/id" of the session shown, "none" without one: for roost.terminal.
    QString logLabel(bool hasSession) const;
    // Recomputes the grid from the size and the cell; emits gridSizeChanged
    // if it differs.
    void updateGridSize();
    // Whether the item is at least one cell wide and high; below that the
    // grid is only the clamp's 1x1 and says nothing about the size.
    bool holdsACell() const;
    // Gives the pane the grid, if the item holds a cell.
    void sendGrid();

    // Both are read and written by the render thread inside updatePaintNode,
    // which runs while the GUI thread is blocked in the scene graph's sync;
    // elsewhere only the GUI thread touches them.
    std::shared_ptr<TerminalSession> Session_;
    // The log label of Session_, and whether the first paint after a change
    // of it is still to be logged. Like Session_, the render thread reads and
    // writes them in updatePaintNode while the GUI thread waits.
    QString LoggedSession_ = QStringLiteral("none");
    bool PaintLogPending_ = false;
    Renderer Renderer_;
    // GUI thread only. Empty if the library could not make one: keys are then
    // ignored.
    std::optional<VtKeyEncoder> KeyEncoder_;
    // The same for the mouse: without one, the mouse is ignored.
    std::optional<VtMouseEncoder> MouseEncoder_;
    // Wheel movement in pixels that has not added up to a whole row yet.
    qreal PendingWheelX_ = 0;
    qreal PendingWheelY_ = 0;
    QtKeyOptions KeyOptions_ = QtKeyOptions::ForThisPlatform();
    int Columns_ = 1;
    int Rows_ = 1;
    // GUI thread only (the render thread only reads HasSelection_ while the
    // GUI thread is blocked).
    // A left press went to the selection and the button is still down.
    bool Selecting_ = false;
    // A middle press was a paste: its motions and its release are not the
    // program's (it never got the press).
    bool MiddlePasted_ = false;
    const QMimeData* SelectionForTest_ = nullptr;
    std::function<bool(const QUrl&)> UrlOpenerForTest_;
    // GUI thread only. The pointer is over the item, at HoverPosition_.
    bool Hovering_ = false;
    QPointF HoverPosition_;
    // The modifier and the cell the link was last looked for with.
    bool LinkModifierHeld_ = false;
    std::optional<QPoint> LinkCell_;
    // New output came while the modifier was held: the polish looks for the
    // link again.
    bool LinkStale_ = false;
    mutable int LinkLookups_ = 0;
    // Drops the link when the window stops being the active one.
    QMetaObject::Connection WindowActive_;
    // The link under the pointer, underlined.
    std::optional<VtTerminal::Link> Link_;
    // The URI of a link a left press with the modifier took; the press,
    // its motions and its release are the item's.
    std::optional<QString> PressedLink_;
    bool HasSelection_ = false;
    QString Title_;
    QString WorkingDirectory_;
    quint64 BellsSeen_ = 0;
    // Where the pointer was last, for the autoscroll ticks.
    QPointF LastPointer_;
    QTimer AutoscrollTimer_;
    // The accepted ref: a map with agent and id, or invalid.
    QVariant SessionRef_;
    // The last value was not a SessionRef.
    bool RefInvalid_ = false;
    // The item has had a real size; a session is not opened before, or the
    // PTY would start at 1x1.
    bool GridKnown_ = false;
    // The pane is a child of the item; made when the first session is shown.
    QPointer<SessionPane> Pane_;
    QString Status_ = QStringLiteral("none");
    QString StatusMessage_;
    bool Superseded_ = false;
};

}  // namespace roost
