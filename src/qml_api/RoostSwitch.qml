import QtQuick
import QtQuick.Controls

// The one on/off switch of the window and the plugins (21-ui.md, "Контролы"):
// a setting that applies at once. A track and a knob in the tokens, `primary`
// on, `textMuted` off (the white knob keeps its contrast). Not `enabled`: the
// track `controlBackground` with a 1 px border `line` (else it vanishes on the
// surface) and the knob `textMuted`, no opacity; the knob still says on (right)
// or off (left). The ring of the keyboard is around the track, outside with a
// gap of 2 px. `text` is the label on the right of the track, in `text`; a
// switch with no text is the track alone (its owner puts the label beside it
// and names the switch with `Accessible.name`). The width is the track and the
// label, not the owner's; the height is `minHeight` or more. `checked` is set
// by the owner, a binding would not survive a click.
Switch {
    id: control

    // The least height; the text and the paddings may make it more.
    property real minHeight: Roost.theme.fieldHeight

    implicitHeight: Math.max(control.minHeight, implicitContentHeight + topPadding + bottomPadding, control.indicator.implicitHeight)
    font: Roost.theme.uiFont
    // The right edge stays on the row's line; the left keeps room for the ring and a hit target of 24.
    padding: 0
    leftPadding: 2 + Roost.theme.cursorRingWidth
    spacing: control.text !== "" ? 12 : 0
    Accessible.name: control.text

    indicator: Rectangle {
        objectName: "switchTrack"
        x: control.leftPadding
        y: (control.height - height) / 2
        implicitWidth: Math.round(40 * Roost.theme.fontScale)
        implicitHeight: Math.round(22 * Roost.theme.fontScale)
        radius: height / 2
        border.width: control.enabled ? 0 : 1
        border.color: Roost.theme.line
        color: !control.enabled ? Roost.theme.controlBackground : control.checked ? Roost.theme.primary : Roost.theme.textMuted

        Rectangle {
            objectName: "switchRing"
            anchors.fill: parent
            anchors.margins: -(2 + Roost.theme.cursorRingWidth)
            visible: control.visualFocus
            radius: height / 2
            color: "transparent"
            border.width: Roost.theme.cursorRingWidth
            border.color: Roost.theme.focus
        }

        Rectangle {
            objectName: "switchKnob"
            x: control.checked ? parent.width - width - 2 : 2
            y: 2
            width: parent.height - 4
            height: width
            radius: width / 2
            color: control.enabled ? Roost.theme.surface : Roost.theme.textMuted
        }
    }

    contentItem: Text {
        objectName: "switchText"
        text: control.text
        font: control.font
        color: control.enabled ? Roost.theme.text : Roost.theme.textMuted
        verticalAlignment: Text.AlignVCenter
        leftPadding: control.indicator.width + control.spacing
    }
    background: null
}
