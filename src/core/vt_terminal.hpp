#pragma once

#include <QByteArray>
#include <QByteArrayView>
#include <QList>
#include <QString>
#include <QStringView>

#include <cstddef>
#include <expected>
#include <functional>
#include <memory>
#include <optional>

#include "core/terminal_theme.hpp"
#include "core/vt_mouse_encoder.hpp"

namespace roost {

// A terminal of libghostty-vt that a session's output is fed into
// (design.md §3): the daemon keeps one per warm session and hands its snapshot
// to the window, which goes on feeding the restored copy.
//
// The stream may be cut anywhere, inside an escape sequence or a UTF-8
// character: the terminal remembers the unfinished part, the snapshot carries
// it, and the restored terminal finishes it with the next bytes. A sequence
// left unfinished for longer than MAX_CONTINUATION_BYTES cannot be
// snapshotted until the stream gets past it.
//
// Queries in the stream (DA, CPR, ...) are answered only when a response
// handler is set: the window's copy must stay silent, or the program would
// get two answers to one query.
class VtTerminal {
public:
    // Gets the bytes to write back to the program. Called from inside Write,
    // and from inside Resize for a size report the program asked for. It may
    // replace or clear the handler, but must not write to, resize or destroy
    // the terminal. It must not throw: an exception ends the process.
    using ResponseHandler = std::function<void(QByteArrayView response)>;

    static constexpr std::size_t MAX_CONTINUATION_BYTES = 1 << 20;
    // Columns and rows each; a cell costs memory whether it is shown or not.
    static constexpr quint16 MAX_SIZE = 2000;

    // Fails for a size outside 1..MAX_SIZE, or when the library cannot create
    // the terminal or set it up; the error names the call that failed.
    static std::expected<VtTerminal, QString> Create(quint16 columns,
                                                     quint16 rows);
    // A terminal in the state the snapshot was taken in, without a response
    // handler. It finishes the sequence the snapshot was cut in, but cannot
    // itself be snapshotted while inside one. Bytes after the snapshot are
    // refused. The snapshot must come from a roostd of the user's:
    // libghostty-vt is not hardened against a crafted one (design.md §3).
    static std::expected<VtTerminal, QString> FromSnapshot(
        QByteArrayView snapshot);

    // A moved-from terminal may only be destroyed or assigned to.
    VtTerminal(VtTerminal&&) noexcept;
    VtTerminal& operator=(VtTerminal&&) noexcept;
    ~VtTerminal();

    void SetResponseHandler(ResponseHandler handler);
    // The default colours of the terminal: what the cells that choose none
    // are drawn in, what the program is told when it asks (OSC 10, 11, 12 for
    // the foreground, background and cursor; OSC 4 for the palette) and, by
    // the luminance of the background, what the colour scheme report (CSI ?
    // 996 n) says. The selection colour is not the terminal's: the renderer
    // draws with it. May be called again at any time, under whatever
    // serializes the terminal.
    std::expected<void, QString> SetColors(const TerminalColors& colors);
    void Write(QByteArrayView bytes);
    // Both sizes must be from 1 to MAX_SIZE, as for Create.
    std::expected<void, QString> Resize(quint16 columns, quint16 rows);
    // Keeps about this many rows of history above the screen: the library
    // prunes whole pages, so it is within a page or so either way. Lowering the
    // limit drops the oldest rows at once. A new terminal has the library's
    // default, about one page (GHOSTTY_TERMINAL_OPT_SCROLLBACK_MAX_BYTES in
    // libghostty-vt's include/ghostty/vt/terminal.h). A snapshot carries the
    // limit to the restored terminal.
    std::expected<void, QString> SetScrollbackLines(std::size_t lines);
    // The rows of history held now.
    std::size_t ScrollbackRows() const;
    // The terminal state in the form FromSnapshot reads. Fails when the library
    // cannot encode it ("cannot take a snapshot: <reason>").
    std::expected<QByteArray, QString> Snapshot() const;
    // VT sequences that recreate the active screen with its scrollback, as
    // far as libghostty-vt can say it: text, styles, hyperlinks, modes, the
    // cursor, scrolling region, tab stops, character sets. The title, colors
    // set by OSC and the saved cursor are left out, though a snapshot keeps
    // them. Snapshots of terminals with equal dumps may still differ in bytes,
    // since those carry ids the library assigns.
    std::expected<QByteArray, QString> Dump() const;
    // The title the program set (OSC 0, OSC 2) and the working directory it
    // reported (OSC 7: the raw value, normally a file:// URI; OSC 9 and
    // OSC 1337 a bare path); empty when none. A snapshot carries both.
    QString Title() const;
    QString WorkingDirectory() const;
    // How many BELs the terminal has seen since it was made or restored. A
    // reader that compares it with its last value misses no bell when
    // notifications are coalesced.
    quint64 BellCount() const;
    // Whether the program turned bracketed paste (mode 2004) on; false too
    // when the library cannot say.
    bool BracketedPaste() const;
    // What to write to the program for a paste of this text: wrapped in
    // ESC[200~ ... ESC[201~ when `bracketed`; with newlines turned into
    // carriage returns when not. It needs no terminal, so the caller may do it
    // outside the session's lock, after reading BracketedPaste under it.
    // Control bytes that could end the bracket or inject commands (ESC, NUL,
    // DEL, ...) become spaces either way, so the text cannot break out. It is
    // not ghostty_terminal_paste: that writes through the terminal's response
    // handler, which the window's copy must not have (it would answer queries
    // twice), and it refuses unsafe text instead of cleaning it.
    static std::expected<QByteArray, QString> EncodePaste(QStringView text,
                                                          bool bracketed);

    // The modes that decide what the mouse wheel does (design.md §3).
    struct WheelModes {
        // Some mouse tracking mode (X10, normal, button, any) is on.
        bool MouseTracking = false;
        // The alternate screen is the active one; it has no scrollback.
        bool AlternateScreen = false;
        // Alternate scroll (1007): on the alternate screen the wheel types
        // cursor keys.
        bool AlternateScroll = false;
        // DECCKM: the arrows are sent as SS3 (ESC O A), not CSI (ESC [ A).
        bool CursorKeysApplication = false;
    };
    // Whether a row of the active area (not the history) contains the text.
    // Any run of blank cells and spaces counts as one space, in both, and the
    // ends are trimmed. Wrapped rows are not joined. False too when the
    // library cannot say.
    bool ScreenShows(const QString& text) const;
    // Fails when the library cannot read one of the modes; the error names
    // which ("cannot read the mouse mode: <reason>").
    std::expected<WheelModes, QString> ReadWheelModes() const;
    // Moves the viewport through the scrollback by whole rows: negative
    // toward older output, positive toward newer. Stops at the top and at
    // the active area. The viewport stays where it is while output arrives,
    // until it is moved to the bottom or the screen is cleared.
    std::expected<void, QString> ScrollViewport(qint64 rows);
    // Back to the active area, where the cursor is.
    std::expected<void, QString> ScrollViewportToBottom();
    // Whether the viewport follows the active area (not scrolled into
    // history).
    std::expected<bool, QString> ViewportAtBottom() const;

    // The selection lives in the terminal, so it follows the text through
    // output and scrollback (design.md §3). The pointer gestures are the
    // library's: it counts the clicks (cell, word, line), makes the
    // selection of a drag, and says when a drag at an edge wants the
    // viewport to scroll. The terminal remembers the gesture; the caller
    // owns the timer.
    //
    // Positions are in pixels from the top-left corner of the character grid
    // and may lie outside it; the cell under them is the nearest one.
    struct SelectionPointer {
        double X = 0;
        double Y = 0;
    };
    // When the press happened, and how soon after the previous one a press
    // still counts as a repeat (double and triple click). Same cell, by the
    // pointer's distance of one cell width.
    struct SelectionClick {
        quint64 TimeNs = 0;
        quint64 RepeatIntervalNs = 0;
    };
    enum class ESelectionAutoscroll { None, Up, Down };

    // A left button press. A single click without a drag selects nothing and
    // clears the selection; the second click selects a word, the third a line.
    std::expected<void, QString> SelectionPress(const SelectionPointer& pointer,
                                                const MouseGeometry& geometry,
                                                const SelectionClick& click);
    // The pointer moved with the left button held since SelectionPress.
    std::expected<void, QString> SelectionDrag(const SelectionPointer& pointer,
                                               const MouseGeometry& geometry);
    // The left button was let go. The selection stays.
    std::expected<void, QString> SelectionRelease(
        const SelectionPointer& pointer, const MouseGeometry& geometry);
    // One step of the timer that runs while SelectionAutoscroll is not None:
    // scrolls the viewport by one row that way and goes on with the drag.
    std::expected<void, QString> SelectionAutoscrollTick(
        const SelectionPointer& pointer, const MouseGeometry& geometry);
    // Which way a drag at the edge wants the viewport to move.
    std::expected<ESelectionAutoscroll, QString> SelectionAutoscroll() const;
    // Forgets a press in progress (clicks and drag), keeping the selection.
    std::expected<void, QString> ResetSelectionGesture();
    // Drops the selection. Does not fail: the result has the shape of the
    // other selection calls.
    std::expected<void, QString> ClearSelection();
    // The terminal clears the selection itself when the text under it is
    // erased, so this is asked again after output.
    std::expected<bool, QString> HasSelection() const;
    // The selected text as plain text, with the lines the terminal wrapped
    // joined and the spaces at the ends of lines trimmed: what Ghostty
    // copies. Empty without a selection.
    std::expected<QString, QString> SelectedText() const;

    // A link the window opens on a click with the link modifier
    // (design.md §3, "Ссылки").
    struct LinkSpan {
        // A row of the viewport and the columns of it the link covers, both
        // ends included.
        quint16 Row = 0;
        quint16 First = 0;
        quint16 Last = 0;

        friend bool operator==(const LinkSpan&, const LinkSpan&) = default;
    };
    struct Link {
        // As the program wrote it (OSC 8) or as the text shows it; not
        // checked or normalized.
        QString Uri;
        // The cells of it in the viewport, top to bottom; a part of the link
        // scrolled out of the viewport has none.
        QList<LinkSpan> Spans;

        friend bool operator==(const Link&, const Link&) = default;
    };
    // The link at a cell of the viewport; empty when there is none, or the
    // cell is outside the viewport.
    //
    // OSC 8: the cell has a URI, and the link is every cell of the viewport
    // with the same URI. The library does not tell the hyperlink id, so two
    // links the program made separately to one URI are one link here.
    //
    // Text: an http:// or https:// URL in the logical line of the cell (rows
    // the terminal wrapped are one line), up to whitespace, a `"` or a `` ` ``,
    // an angle bracket or a box-drawing character. At its end, sentence
    // punctuation (`.,;:!?`), a `'` that closes no `'` of the URL, and a `)`
    // or `]` without a `(` or `[` before it are not part of it (a `'` inside,
    // as in `?a='b'&c`, is). The line is read at most
    // MAX_LINK_CELLS cells each way from the cell's row, so a longer URL is
    // cut.
    static constexpr int MAX_LINK_CELLS = 4096;
    std::expected<std::optional<Link>, QString> LinkAt(quint16 column,
                                                       quint16 row) const;

private:
    friend class VtKeyEncoder;
    friend class VtMouseEncoder;
    friend class VtRenderState;
    struct State;

    explicit VtTerminal(std::unique_ptr<State> state);
    // The libghostty-vt handle (a GhosttyTerminal), for VtRenderState and
    // VtKeyEncoder only,
    // so that no library type shows in this header.
    void* NativeHandle() const;

    std::unique_ptr<State> State_;
};

}  // namespace roost
