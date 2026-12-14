import QtQuick
import QtQuick.Controls
import Roost.Api

// The button of the chat plugin, in the light style (design.md §18), shared by
// the panel (ChatPanel.qml) and the settings page (ChatSettings.qml). The
// plugin does not import it from the shell: it follows the same tokens as
// FormButton of the shell and PanelButton of the sessions list.
Button {
    id: control

    // The main button: the accepting one.
    property bool primary: false

    implicitHeight: Math.max(34, implicitContentHeight + topPadding + bottomPadding)
    leftPadding: 12
    rightPadding: 12
    font: Roost.theme.rowFont

    Keys.onReturnPressed: {
        if (control.enabled && control.visible) {
            control.clicked();
        }
    }
    Keys.onEnterPressed: {
        if (control.enabled && control.visible) {
            control.clicked();
        }
    }

    contentItem: Text {
        text: control.text
        font: control.font
        elide: Text.ElideRight
        horizontalAlignment: Text.AlignHCenter
        verticalAlignment: Text.AlignVCenter
        color: !control.enabled ? Roost.theme.textMuted : control.primary ? Roost.theme.primaryText : control.hovered ? Roost.theme.text : Roost.theme.textSecondary
    }

    background: Rectangle {
        implicitWidth: 64
        radius: Roost.theme.radiusControl
        color: !control.enabled ? Roost.theme.controlBackground : control.primary ? (control.down ? Roost.theme.primaryPressed : control.hovered ? Roost.theme.primaryHover : Roost.theme.primary) : (control.down ? Roost.theme.pressedBackground : control.hovered ? Roost.theme.hoverBackground : Roost.theme.surface)
        border.width: 1
        border.color: control.primary && control.enabled ? color : Roost.theme.line

        // The ring of the focus, outside with a gap of 2 px.
        Rectangle {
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
