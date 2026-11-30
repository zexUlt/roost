import QtQuick
import QtQuick.Controls
import Roost.Api

// The on/off switch of a form (docs/design/18-style.md): a track and a knob in
// the tokens (derived, no mockup), `primary` on, `textMuted` off (the white
// knob keeps its contrast). Not `enabled`: as the FormButton that is not, the
// track `controlBackground` with a 1 px border `line` (else it vanishes on the
// surface) and the knob `textMuted`, no opacity; the knob still says on (right)
// or off (left). The ring of the keyboard is around the track, outside with a gap of 2 px, as at
// FormButton. `checked` is set by the form, a binding would not survive a click.
Switch {
    id: control

    checked: true
    implicitHeight: 38
    indicator: Rectangle {
        objectName: "switchTrack"
        x: control.leftPadding
        y: (control.height - height) / 2
        implicitWidth: 40
        implicitHeight: 22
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
    background: null
}
