import QtQuick
import QtQuick.Controls
import Roost.Api

// A button of the toolbar (Linux only: macOS has the native menu bar) in the
// light style, derived with no mockup (design.md §18): `radiusControl`,
// `hoverBackground` under the mouse, the ring of the focus outside with a gap of
// 2 px. The Fusion button is restyled by its own background and content, no
// Controls style.
ToolButton {
    id: control

    // The key of the command of the button in the window's keymap table, "" if
    // it has none on this platform; the tooltip shows it (design.md §19, "Где
    // искать команду").
    property string key: ""

    ToolTip.visible: hovered && key !== ""
    ToolTip.delay: 600
    ToolTip.text: key

    implicitHeight: 34
    leftPadding: 12
    rightPadding: 12
    font: Roost.theme.rowFont

    contentItem: Text {
        text: control.text
        font: control.font
        elide: Text.ElideRight
        horizontalAlignment: Text.AlignHCenter
        verticalAlignment: Text.AlignVCenter
        color: !control.enabled ? Roost.theme.textMuted : control.hovered ? Roost.theme.text : Roost.theme.textSecondary
    }

    background: Rectangle {
        implicitWidth: 34
        radius: Roost.theme.radiusControl
        color: control.down ? Roost.theme.pressedBackground : control.hovered ? Roost.theme.hoverBackground : "transparent"

        Rectangle {
            objectName: "focusRing"
            anchors.fill: parent
            anchors.margins: -(2 + Roost.theme.cursorRingWidth)
            visible: control.visualFocus
            radius: Roost.theme.radiusControl + 2 + Roost.theme.cursorRingWidth
            color: "transparent"
            border.width: Roost.theme.cursorRingWidth
            border.color: Roost.theme.focus
        }
    }
}
