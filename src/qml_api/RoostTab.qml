import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// A segment of a plate of tabs (18-style.md, "вкладки вопросов карточки
// диалога", "вкладки панели Files"): the chosen one is a card, the rest sit on
// the plate. `label` is the name, it is cut with a dot-dot-dot (and a tooltip
// of the whole name) when the segment is narrower than it; `count` is a
// number after the name that is never cut, -1 for none; `markPaths` is the
// inside of a 24 by 24 Tabler <svg> before the name, "" for none. The owner
// sets `current`, the keys and the width; `text` is the name and the number,
// for the reader of the screen. The parts are `<objectName>Mark`, `Text` and
// `Count`.
TabButton {
    id: control

    property string label: ""
    property int count: -1
    property bool current: false
    property string markPaths: ""

    text: count >= 0 ? label + " " + count : label
    font: Roost.theme.rowFont
    horizontalPadding: Roost.theme.space
    verticalPadding: 6 // grid-exception: 18-style.md, plate of a tab
    checkable: false
    ToolTip.visible: hovered && labelText.truncated
    ToolTip.delay: 600
    ToolTip.text: control.label

    // The row is as wide as its parts, in the middle of a wider segment, and
    // only the name gives way when the segment is narrower.
    contentItem: Item {
        implicitWidth: parts.implicitWidth
        implicitHeight: parts.implicitHeight

        RowLayout {
            id: parts

            x: (parent.width - width) / 2
            width: Math.min(implicitWidth, parent.width)
            height: parent.height
            spacing: Roost.theme.spaceSmall

            Icon {
                objectName: control.objectName + "Mark"
                visible: control.markPaths !== ""
                Layout.minimumWidth: implicitWidth
                paths: control.markPaths
                size: Math.round(16 * Roost.theme.fontScale)
                color: labelText.color
            }

            Text {
                id: labelText

                objectName: control.objectName + "Text"
                Layout.fillWidth: true
                text: control.label
                font: control.font
                elide: Text.ElideRight
                verticalAlignment: Text.AlignVCenter
                color: !control.enabled ? Roost.theme.textMuted : control.current ? Roost.theme.focus : control.hovered ? Roost.theme.text : Roost.theme.textSecondary
            }

            Text {
                objectName: control.objectName + "Count"
                visible: control.count >= 0
                Layout.minimumWidth: implicitWidth
                text: control.count
                font: Roost.theme.withWeight(control.font, control.font.weight, true)
                verticalAlignment: Text.AlignVCenter
                color: labelText.color
            }
        }
    }

    background: Rectangle {
        radius: Roost.theme.radiusControl
        color: control.current ? Roost.theme.surface : control.hovered ? Roost.theme.hoverBackground : "transparent"

        Rectangle {
            objectName: "focusRing"
            anchors.fill: parent
            anchors.margins: -(2 + Roost.theme.cursorRingWidth)
            visible: control.visualFocus
            radius: parent.radius + 2 + Roost.theme.cursorRingWidth
            color: "transparent"
            border.width: Roost.theme.cursorRingWidth
            border.color: Roost.theme.focus
        }
    }
}
