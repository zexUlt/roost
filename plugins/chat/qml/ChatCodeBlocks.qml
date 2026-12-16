import QtQuick
import Roost.Api
import RoostChat

// The card of each block of code of a message, drawn from the document of the
// message's TextEdit (ChatMarkdown.codeBlocks, in the coordinates of the document): the one TextEdit keeps the
// selection, the lists and the quote, and ChatMarkdown.html leaves the room in
// the document for the padding and the header. `chrome` false is the plate,
// which the owner puts behind the text (z below it); true is the language and
// Copy over it. Both stand on the padding of the card, `padding` from its edge.
Item {
    id: root

    // The blocks, as ChatMarkdown.codeBlocks gives them.
    property var blocks: []
    property bool chrome: false
    // Where the document starts in the TextEdit (its topPadding).
    property real originY: 0
    // What ChatMarkdown.html was given: the room around the lines, and the height
    // of the line of the language and Copy.
    property int padding: 12
    property real labelHeight: 24
    // The step of the grid of the card (a third of the padding, as in
    // codeGap of chat_quote.hpp): the gap in the header, and from the corner.
    readonly property real gap: padding / 3

    // The count is the model: a block that opens or closes while the message
    // streams does not remake the cards of the others (and the "Copied" of one).
    Repeater {
        model: root.blocks.length

        delegate: Item {
            id: card

            required property int index
            readonly property var block: root.blocks[index] ?? ({
                    "language": "",
                    "code": "",
                    "x": 0,
                    "y": 0,
                    "width": 0,
                    "height": 0
                })
            property bool copied: false

            x: block.x
            y: block.y + root.originY
            width: block.width
            height: block.height

            Rectangle {
                objectName: root.chrome ? "" : "chatCodeBackground"
                anchors.fill: parent
                visible: !root.chrome
                radius: Roost.theme.radiusControl
                color: Roost.theme.codeBackground
            }

            Text {
                objectName: root.chrome ? "chatCodeLanguage" : ""
                x: root.padding
                y: root.padding
                width: copyButton.x - x - root.gap
                height: root.labelHeight
                verticalAlignment: Text.AlignVCenter
                text: card.block.language
                visible: root.chrome && card.block.language !== ""
                elide: Text.ElideRight
                font: Roost.theme.metaFont
                color: Roost.theme.textSecondary
            }

            Timer {
                id: reset

                interval: 1500
                onTriggered: card.copied = false
            }

            // Not in the Tab order and not a taker of the keyboard (as
            // ToEndButton): the input keeps it.
            Item {
                id: copyButton

                objectName: root.chrome ? "chatCodeCopy" : ""
                // The whole line of the header is the target (24 high at the least).
                // A block with no language has no line of its own: Copy is in the
                // corner, over the padding.
                x: card.width - width - root.padding
                y: card.block.language !== "" ? root.padding : root.gap
                width: row.implicitWidth + 2 * root.gap
                height: root.labelHeight
                visible: root.chrome

                Accessible.role: Accessible.Button
                Accessible.name: card.copied ? "Copied" : "Copy"
                Accessible.onPressAction: copyMouse.clicked(null)

                Rectangle {
                    anchors.fill: parent
                    radius: Roost.theme.radiusControl
                    color: copyMouse.containsMouse ? Roost.theme.hoverBackground : Roost.theme.codeBackground
                    visible: card.block.language === "" || copyMouse.containsMouse
                }

                Row {
                    id: row

                    anchors.centerIn: parent
                    spacing: Roost.theme.spaceSmall

                    Icon {
                        objectName: root.chrome ? "chatCodeCopyIcon" : ""
                        size: Math.round(root.labelHeight * 2 / 3)
                        anchors.verticalCenter: parent.verticalCenter
                        // Tabler Icons, icons/outline/copy.svg (THIRD_PARTY_LICENSES).
                        paths: '<path d="M7 9.667a2.667 2.667 0 0 1 2.667 -2.667h8.666a2.667 2.667 0 0 1 2.667 2.667v8.666a2.667 2.667 0 0 1 -2.667 2.667h-8.666a2.667 2.667 0 0 1 -2.667 -2.667z"/><path d="M4.012 16.737a2.005 2.005 0 0 1 -1.012 -1.737v-10c0 -1.1 .9 -2 2 -2h10c.75 0 1.158 .385 1.5 1"/>'
                        color: label.color
                    }

                    Text {
                        id: label

                        objectName: root.chrome ? "chatCodeCopyLabel" : ""
                        anchors.verticalCenter: parent.verticalCenter
                        text: card.copied ? "Copied" : "Copy"
                        font: Roost.theme.metaFont
                        color: copyMouse.containsMouse ? Roost.theme.text : Roost.theme.textSecondary
                    }
                }

                MouseArea {
                    id: copyMouse

                    anchors.fill: parent
                    hoverEnabled: true
                    cursorShape: Qt.ArrowCursor
                    onClicked: {
                        ChatClipboard.setText(card.block.code);
                        card.copied = true;
                        reset.restart();
                        Accessible.announce("Copied", Accessible.Polite);
                    }
                }
            }
        }
    }
}
