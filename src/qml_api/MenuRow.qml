import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// An item of a RoostMenu: `controlHeight` high or more, the hovered or highlighted one on
// `hoverBackground`, a disabled one in `textMuted`.
MenuItem {
    id: control

    implicitHeight: Math.max(Roost.theme.controlHeight, implicitContentHeight + topPadding + bottomPadding)
    // From the texts directly, not from the RowLayout below: a layout knows
    // its implicitWidth only after a polish pass, one event-loop turn after
    // the row is made, so a menu that reads it right at popup() (to decide
    // its own width and, for a cascaded submenu, which side to open on) can
    // see a smaller, stale width for a moment (#977). Reading the Text items
    // is synchronous.
    // Rounded up: a text given its implicit width less a rounding error of the
    // layout is elided ("Down: probe.gau…").
    implicitWidth: Math.ceil(leftPadding + rightPadding + label.implicitWidth + (noteLabel.visible ? rowSpacing.spacing + noteLabel.implicitWidth : 0) + (keyLabel.visible ? rowSpacing.spacing + keyLabel.implicitWidth : 0))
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
        id: rowSpacing

        spacing: 8

        Text {
            id: label

            Layout.fillWidth: true
            text: control.text
            // A text may come from a manifest of a plugin: not markup.
            textFormat: Text.PlainText
            font: control.font
            elide: Text.ElideRight
            verticalAlignment: Text.AlignVCenter
            color: control.enabled ? Roost.theme.text : Roost.theme.textMuted
        }

        Text {
            id: noteLabel

            objectName: "menuRowNote"
            visible: control.note !== ""
            text: control.note
            font: control.font
            verticalAlignment: Text.AlignVCenter
            color: Roost.theme.textMuted
        }

        Text {
            id: keyLabel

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
