import QtQuick
import QtQuick.Controls

// The "to end" button of a feed that grows downwards (21-ui.md, "Лента, которая
// растёт вниз"): the chat and the log panel show it at the bottom edge while
// the view is not at the end. The owner places it, sets `visible` and does the
// click (follow again, scroll to the end). It does not take the keyboard and is
// not in the Tab order: the keyboard's way to the end is End, and the focus
// stays where it was.
Button {
    id: control

    focusPolicy: Qt.NoFocus
    z: 2
    implicitHeight: 34
    leftPadding: 12
    rightPadding: 12
    font: Roost.theme.rowFont

    contentItem: Row {
        spacing: 6

        Icon {
            objectName: "toEndIcon"
            anchors.verticalCenter: parent.verticalCenter
            // Tabler arrow-down (THIRD_PARTY_LICENSES)
            paths: '<path d="M12 5l0 14"/><path d="M18 13l-6 6"/><path d="M6 13l6 6"/>'
            color: label.color
        }

        Text {
            id: label

            anchors.verticalCenter: parent.verticalCenter
            text: control.text
            font: control.font
            elide: Text.ElideRight
            color: control.hovered ? Roost.theme.text : Roost.theme.textSecondary
        }
    }

    background: Rectangle {
        implicitWidth: 64
        radius: Roost.theme.radiusControl
        color: control.down ? Roost.theme.pressedBackground : control.hovered ? Roost.theme.hoverBackground : Roost.theme.surface
        border.width: 1
        border.color: Roost.theme.line
    }
}
