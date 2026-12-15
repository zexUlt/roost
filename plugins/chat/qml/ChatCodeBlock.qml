import QtQuick
import Roost.Api
import RoostChat

// A fenced block of code of a message in the feed (ChatPanel.qml): a plate of
// `codeBackground` with a header, the language at the left and a Copy button
// at the right, over the lines of code. Both sit inside the plate's padding
// (`padding`), the lines too. Copy puts `code`, the text with no markup, on
// the clipboard. The lines are a read-only TextEdit of their own, so that a
// part of them can be selected, copied and quoted as the prose is; a selection
// does not run from the prose into the block, each TextEdit has its own.
Rectangle {
    id: root

    objectName: "chatCodeBlock"

    // The HTML of the lines (ChatMarkdown.segments), coloured by the language.
    property string html: ""
    // The language as the agent wrote it, or "".
    property string language: ""
    // The lines as they are: what Copy copies.
    property string code: ""
    readonly property int padding: Roost.theme.panelGap
    readonly property alias textEdit: codeText
    // The lines have the keyboard (a selection is there to copy or quote).
    readonly property bool hasKeyboard: codeText.activeFocus

    // The text of the block's own selection changed, or a printable key
    // reached it (the panel gives it to the input).
    signal selectionChanged
    signal textTyped(string text)

    function deselect() {
        codeText.deselect();
    }

    implicitHeight: header.y + header.height + codeText.implicitHeight + padding
    radius: Roost.theme.radiusControl
    color: Roost.theme.codeBackground

    Item {
        id: header

        x: root.padding
        y: 4
        width: root.width - 2 * root.padding
        height: copy.height

        Text {
            objectName: "chatCodeLanguage"
            anchors.left: parent.left
            anchors.right: copy.left
            anchors.verticalCenter: parent.verticalCenter
            text: root.language
            visible: root.language !== ""
            elide: Text.ElideRight
            font: Roost.theme.metaFont
            color: Roost.theme.textSecondary
        }

        // The icon, not the button, stands on the padding: the button is
        // 6 pt wider than the icon on each side.
        RoostIconButton {
            id: copy

            objectName: "chatCodeCopy"
            anchors.right: parent.right
            anchors.rightMargin: -(width - iconSize) / 2
            anchors.verticalCenter: parent.verticalCenter
            tip: "Copy code"
            // Tabler Icons, icons/outline/copy.svg (THIRD_PARTY_LICENSES).
            paths: '<path d="M7 9.667a2.667 2.667 0 0 1 2.667 -2.667h8.666a2.667 2.667 0 0 1 2.667 2.667v8.666a2.667 2.667 0 0 1 -2.667 2.667h-8.666a2.667 2.667 0 0 1 -2.667 -2.667z"/><path d="M4.012 16.737a2.005 2.005 0 0 1 -1.012 -1.737v-10c0 -1.1 .9 -2 2 -2h10c.75 0 1.158 .385 1.5 1"/>'
            onClicked: ChatClipboard.setText(root.code)
        }
    }

    TextEdit {
        id: codeText

        objectName: "chatCodeText"
        x: root.padding
        y: header.y + header.height
        width: root.width - 2 * root.padding
        text: root.html
        textFormat: TextEdit.RichText
        wrapMode: TextEdit.Wrap
        font: Roost.theme.rowFont
        color: Roost.theme.text
        readOnly: true
        selectByMouse: true
        selectByKeyboard: true
        // As the prose: a plain click leaves the keyboard where it is, a
        // selection takes it, and stays when it leaves.
        activeFocusOnPress: false
        persistentSelection: true
        cursorVisible: false
        selectionColor: Roost.theme.selection
        selectedTextColor: Roost.theme.textStrong

        HoverHandler {
            cursorShape: Qt.IBeamCursor
        }

        onSelectedTextChanged: {
            root.selectionChanged();
            if (selectedText !== "") {
                forceActiveFocus();
            }
        }

        Keys.onPressed: event => {
            if (event.text !== "" && !(event.modifiers & (Qt.ControlModifier | Qt.MetaModifier)) && !/[\x00-\x1f\x7f]/.test(event.text)) {
                root.textTyped(event.text);
                event.accepted = true;
            }
        }
    }
}
