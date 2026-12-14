import QtQuick
import QtQuick.Controls
import Roost.Api

// A button of a dialog or of a form in the light style (design.md §18):
// quiet by default, primary when `primary`, with no fill and no frame until the
// mouse is over it when `flat` (an action beside a main one). The Fusion button
// is restyled by its own background and content, as the style guide asks; no
// Controls style.
Button {
    id: control

    // The main button of the dialog: the accepting one.
    property bool primary: false
    // The main button of a dialog whose action cannot be taken back: filled
    // with the colour of the error instead of the primary one.
    property bool destructive: false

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
        color: !control.enabled ? Roost.theme.textMuted : control.primary || control.destructive ? Roost.theme.primaryText : control.hovered ? Roost.theme.text : Roost.theme.textSecondary
    }

    background: Rectangle {
        implicitWidth: 64
        radius: Roost.theme.radiusControl
        color: !control.enabled ? Roost.theme.controlBackground : control.destructive ? (control.down ? Roost.theme.errorPressed : control.hovered ? Roost.theme.errorHover : Roost.theme.error) : control.primary ? (control.down ? Roost.theme.primaryPressed : control.hovered ? Roost.theme.primaryHover : Roost.theme.primary) : (control.down ? Roost.theme.pressedBackground : control.hovered ? Roost.theme.hoverBackground : control.flat ? "transparent" : Roost.theme.surface)
        border.width: control.flat && control.enabled && !control.primary && !control.destructive ? 0 : 1
        border.color: (control.primary || control.destructive) && control.enabled ? color : Roost.theme.line

        // The ring of the focus, outside with a gap of 2 px.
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
