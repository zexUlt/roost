import QtQuick
import Roost.Api
import RoostChat

// The markdown of a message of the agent (its answer, its thought). Selectable,
// so a part of it can be copied or quoted (chat.quote); the colour of a link is
// baked into the HTML (safeMarkdown), as TextEdit has no linkColor of its own.
TextEdit {
    id: message

    // The panel (ChatPanel.qml): the HTML, the quote and the selection are its.
    required property var panel
    // The input of the panel: a printable key goes there.
    required property Item field
    required property string markdown
    // The delegate of the feed it lies in: it moves when what is above grows.
    property Item row: parent

    // The HTML of this message. `text` follows it
    // only when it differs from the last one: a
    // bump of ChatMarkdown.revision (code coloured
    // in any message) that leaves this HTML as it
    // was would make TextEdit compare it with its
    // re-serialised document, find a difference,
    // rebuild the document and drop the selection.
    property string html: panel.safeMarkdown(markdown, ChatMarkdown.revision)
    // A selection that the new HTML still has at the same place is put
    // back (a streaming message sets its text again at every delta),
    // and does not take the keyboard for it.
    property bool restoring: false
    function setHtml() {
        const from = selectionStart;
        const to = selectionEnd;
        const selected = selectedText;
        text = html;
        if (selected !== "" && getText(from, to) === selected) {
            restoring = true;
            select(from, to);
            restoring = false;
        }
    }
    onHtmlChanged: setHtml()
    Component.onCompleted: setHtml()

    textFormat: TextEdit.RichText
    wrapMode: TextEdit.Wrap
    font: Roost.theme.rowFont
    color: Roost.theme.text
    readOnly: true
    selectByMouse: true
    selectByKeyboard: true
    // A plain click does not take the keyboard
    // from the input (as the Text this was); a
    // selection does, so the keys of the
    // selection (chat.quote, Copy) reach it. The
    // selection stays when the keyboard leaves
    // (the palette, the button): the panel keeps
    // the one message that has it (noteSelection).
    activeFocusOnPress: false
    persistentSelection: true
    cursorVisible: false
    selectionColor: Roost.theme.selection
    selectedTextColor: Roost.theme.textStrong
    // A link of the answer opens in the
    // browser; the scheme of the text is not the
    // text's to choose, so only these three open.
    onLinkActivated: link => {
        if (/^(https?|mailto):/i.test(link)) {
            Qt.openUrlExternally(link);
        } else {
            console.info("chat: a link is not opened: " + link);
        }
    }

    // The cards of the blocks of code: the plate behind
    // the text, the language and Copy over it.
    readonly property var codeBlocks: ChatMarkdown.codeBlocks(message.textDocument, message.text, message.width, message.contentWidth, message.contentHeight, message.panel.codePadding, message.panel.codeLabelHeight)
    // A layout drops the margin of the first block and the last one: the
    // card that reaches out of the document gets the room as padding.
    topPadding: codeBlocks.reduce((most, block) => Math.max(most, -block.y), 0)
    bottomPadding: codeBlocks.reduce((most, block) => Math.max(most, block.y + block.height - contentHeight), 0)

    ChatCodeBlocks {
        padding: message.panel.codePadding
        labelHeight: message.panel.codeLabelHeight
        originY: message.topPadding
        blocks: message.codeBlocks
        z: -1
    }

    ChatCodeBlocks {
        padding: message.panel.codePadding
        labelHeight: message.panel.codeLabelHeight
        originY: message.topPadding
        blocks: message.codeBlocks
        chrome: true
        z: 1
    }

    HoverHandler {
        cursorShape: message.hoveredLink !== "" ? Qt.PointingHandCursor : Qt.IBeamCursor
    }

    onSelectedTextChanged: {
        message.panel.noteSelection(message);
        if (selectedText !== "" && !restoring) {
            forceActiveFocus();
        }
    }

    // The message cannot take text: a printable key
    // goes to the input, which takes the keyboard
    // and the text.
    Keys.onPressed: event => {
        if (event.text !== "" && !(event.modifiers & (Qt.ControlModifier | Qt.MetaModifier)) && !/[\x00-\x1f\x7f]/.test(event.text)) {
            message.field.forceActiveFocus();
            message.field.insert(message.field.cursorPosition, event.text);
            event.accepted = true;
        }
    }

    // The context menu of the message: it only
    // takes the right button, so the left one
    // still selects text as TextEdit does on its
    // own.
    MouseArea {
        anchors.fill: parent
        acceptedButtons: Qt.RightButton
        onClicked: menu.popup()
    }

    RoostMenu {
        id: menu

        objectName: "chatRowMenu"

        MenuRow {
            objectName: "chatCopyMenuItem"
            text: "Copy"
            // No command of the keymap stands behind this Copy: the standard key of the platform.
            key: Roost.copyKey
            enabled: message.selectedText !== ""
            onTriggered: message.copy()
        }

        MenuRow {
            objectName: "chatQuoteMenuItem"
            text: "Quote in Reply"
            key: {
                Roost.keymapRevision;
                return Roost.keyOf("chat.quote");
            }
            enabled: message.selectedText !== ""
            onTriggered: message.panel.quoteSelection(message)
        }
    }
}
