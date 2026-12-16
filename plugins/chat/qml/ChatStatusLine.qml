import QtQuick
import QtQuick.Controls
import Roost.Api

// The status line of Claude Code under the input of the chat (ChatPanel.qml,
// 06-panels.md): the rows that the backend cut from the output of the user's
// command, `chat.statusLine` = {rows: [[{t, fg?, b?, d?, i?, u?, href?}]],
// padding}. The window only draws them: ANSI colours 0-15 take theme colours,
// a `#rrggbb` is the script's own, a link opens in the browser when it is
// http or https. A row is selectable text; a row that does not fit is cut at
// the right edge and ends in an ellipsis (the whole text is selected and
// copied, and is in the tooltip). No rows, no item.
//
// `columnsRequested(n)` tells the panel the width of the column in characters
// of the meta font, which the backend gives the command as COLUMNS; it comes
// 250 ms after the width stopped changing, and when `active` turns on.
Column {
    id: root

    objectName: "chatStatusLine"

    // The ChatModel of the session, or null.
    property var chat: null
    // The panel shows a loaded chat: the width is worth telling.
    property bool active: false

    readonly property var line: chat !== null ? chat.statusLine : ({})
    readonly property var rows: line.rows !== undefined ? line.rows : []
    readonly property int padding: line.padding !== undefined ? line.padding : 0
    readonly property real charWidth: probe.advanceWidth / probe.text.length
    // The width of the column, as Claude Code gives it: the padding is for the
    // script to subtract.
    readonly property int columns: charWidth > 0 ? Math.max(1, Math.floor(width / charWidth)) : 80

    signal columnsRequested(int columns)
    // A printable key that reached a row: the text goes to the input.
    signal textTyped(string text)
    // The row that had the keyboard went away (the status changed under it):
    // the panel gives the keyboard back to the input.
    signal focusReturned

    visible: rows.length > 0
    spacing: 0

    // ANSI colours 0-15 as the theme has them: no token is made for each.
    function ansiColor(index) {
        const theme = Roost.theme;
        const colors = [theme.textSecondary, theme.error, theme.stateWorking, theme.warning, theme.accent, theme.attention, theme.focus, theme.text, theme.textMuted, theme.error, theme.stateWorking, theme.warning, theme.accent, theme.attention, theme.focus, theme.textStrong];
        return colors[index];
    }

    function escaped(text) {
        return text.replace(/&/g, "&amp;").replace(/</g, "&lt;").replace(/>/g, "&gt;");
    }

    // The HTML of a row: a span a style, spaces kept as they are.
    function rowHtml(spans) {
        let html = "";
        for (const span of spans) {
            let color = span.fg === undefined ? Roost.theme.textSecondary : typeof span.fg === "number" ? ansiColor(span.fg) : span.fg;
            if (span.d) {
                color = Qt.tint(color, Qt.alpha(Roost.theme.panelBackground, 0.45));
            }
            const hasLink = span.href !== undefined;
            let style = "white-space:pre;color:" + color;
            if (span.b) {
                style += ";font-weight:600";
            }
            if (span.i) {
                style += ";font-style:italic";
            }
            if (span.u || hasLink) {
                style += ";text-decoration:underline";
            }
            const text = "<span style=\"" + style + "\">" + escaped(span.t) + "</span>";
            html += hasLink ? "<a href=\"" + span.href.replace(/&/g, "&amp;").replace(/"/g, "&quot;") + "\" style=\"color:" + (span.fg === undefined ? Roost.theme.accent : color) + "\">" + text + "</a>" : text;
        }
        return html;
    }

    function plainText(spans) {
        return spans.map(span => span.t).join("");
    }

    onColumnsChanged: columnsTimer.restart()
    onActiveChanged: if (active)
        columnsTimer.restart()

    Timer {
        id: columnsTimer

        interval: 250
        onTriggered: if (root.active && root.width > 0)
            root.columnsRequested(root.columns)
    }

    // The width of one character of the meta font: ten of them, measured.
    TextMetrics {
        id: probe

        font: Roost.theme.metaFont
        text: "0000000000"
    }

    Repeater {
        // By count, the spans read from rows: the modelData of an array model
        // came as a reference object, with no iterator, on the macOS CI.
        model: root.rows.length

        delegate: Item {
            id: row

            required property int index
            readonly property var spans: root.rows[index] ?? []
            readonly property string plain: root.plainText(spans)

            objectName: "chatStatusLineRow"
            width: root.width
            height: Math.max(text.contentHeight, Math.ceil(probe.height))

            // Clips what does not fit: the TextEdit alone drew a glyph
            // past its own width.
            Item {
                id: viewport

                x: root.padding * root.charWidth
                width: Math.max(0, parent.width - 2 * x)
                height: parent.height
                clip: true

                TextEdit {
                    id: text

                    objectName: "chatStatusLineText"
                    width: viewport.width
                    height: viewport.height
                    readOnly: true
                    selectByMouse: true
                    selectByKeyboard: true
                    // A click does not take the keyboard from the input; a
                    // selection made with the mouse does, so Copy reaches it
                    // (as in the feed). The row changing under a selection
                    // does not.
                    activeFocusOnPress: false
                    persistentSelection: true
                    cursorVisible: false
                    wrapMode: TextEdit.NoWrap
                    textFormat: TextEdit.RichText
                    text: root.rowHtml(row.spans)
                    font: Roost.theme.metaFont
                    color: Roost.theme.textSecondary
                    selectionColor: Roost.theme.selection
                    selectedTextColor: Roost.theme.textStrong
                    Accessible.role: Accessible.StaticText
                    Accessible.name: "Status line " + row.plain

                    Component.onDestruction: if (activeFocus)
                        root.focusReturned()
                    // A row kept by the count gets new text instead.
                    onTextChanged: if (activeFocus)
                        root.focusReturned()

                    onSelectedTextChanged: if (selectedText !== "" && hover.hovered)
                        forceActiveFocus()

                    // The row cannot take text: a printable key goes to the
                    // input.
                    Keys.onPressed: event => {
                        if (event.text !== "" && !(event.modifiers & (Qt.ControlModifier | Qt.MetaModifier)) && !/[\x00-\x1f\x7f]/.test(event.text)) {
                            root.textTyped(event.text);
                            event.accepted = true;
                        }
                    }

                    // Only http and https open, as the links of the answers do.
                    onLinkActivated: link => {
                        if (/^https?:/i.test(link)) {
                            Qt.openUrlExternally(link);
                        } else {
                            console.info("chat: a link is not opened: " + link);
                        }
                    }

                    HoverHandler {
                        id: hover

                        cursorShape: text.hoveredLink !== "" ? Qt.PointingHandCursor : Qt.IBeamCursor
                    }
                }
            }

            // The end of a row that does not fit.
            Rectangle {
                objectName: "chatStatusLineEllipsis"
                visible: text.contentWidth > viewport.width + 1
                anchors.right: viewport.right
                anchors.top: viewport.top
                width: ellipsis.implicitWidth + 4
                height: text.height
                color: Roost.theme.panelBackground

                Label {
                    id: ellipsis

                    anchors.right: parent.right
                    anchors.rightMargin: 2
                    text: "…"
                    font: Roost.theme.metaFont
                    color: Roost.theme.textSecondary
                }
            }

            ToolTip.visible: hover.hovered && text.contentWidth > text.width + 1 && text.hoveredLink === ""
            ToolTip.delay: 600
            ToolTip.text: row.plain
        }
    }
}
