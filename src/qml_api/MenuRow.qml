import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// An item of a RoostMenu: `controlHeight` high or more, the hovered or highlighted one on
// `hoverBackground`, a disabled one in `textMuted`.
MenuItem {
    id: control

    implicitHeight: Math.max(Roost.theme.controlHeight, implicitContentHeight + topPadding + bottomPadding)
    Accessible.role: Accessible.MenuItem
    Accessible.name: control.text
    leftPadding: 12
    rightPadding: 12
    font: Roost.theme.rowFont

    // A muted word after the text ("experimental"); "" for none.
    property string note: ""
    // The key of the command of the item ("Cmd+C"), muted at the right edge;
    // "" for none. It is shown, not bound: the command owns the key.
    property string key: ""

    contentItem: RowLayout {
        spacing: 8

        Text {
            Layout.fillWidth: true
            text: control.text
            font: control.font
            elide: Text.ElideRight
            verticalAlignment: Text.AlignVCenter
            color: control.enabled ? Roost.theme.text : Roost.theme.textMuted
        }

        Text {
            objectName: "menuRowNote"
            visible: control.note !== ""
            text: control.note
            font: control.font
            verticalAlignment: Text.AlignVCenter
            color: Roost.theme.textMuted
        }

        Text {
            objectName: "menuRowKey"
            visible: control.key !== ""
            text: control.key
            font: control.font
            verticalAlignment: Text.AlignVCenter
            color: Roost.theme.textMuted
        }
    }

    background: Rectangle {
        radius: Roost.theme.radiusControl
        color: control.highlighted ? Roost.theme.hoverBackground : "transparent"
    }
}
