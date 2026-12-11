import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Roost.Api

// An item of a RoostMenu: 34 high, the hovered or highlighted one on
// `hoverBackground`, a disabled one in `textMuted`.
MenuItem {
    id: control

    implicitHeight: 34
    leftPadding: 12
    rightPadding: 12
    font: Roost.theme.rowFont

    // A muted word after the text ("experimental"); "" for none.
    property string note: ""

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
    }

    background: Rectangle {
        radius: Roost.theme.radiusControl
        color: control.highlighted ? Roost.theme.hoverBackground : "transparent"
    }
}
