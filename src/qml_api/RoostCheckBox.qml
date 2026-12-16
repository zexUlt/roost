import QtQuick
import QtQuick.Controls

// The one check box of the window and the plugins (21-ui.md, "Контролы"): a
// choice in a form that a button confirms later, and the nested settings under
// a switch; a setting that applies at once is a RoostSwitch. A square of 20,
// `radiusSmall`, a frame 1 `textMuted`; on, the fill `primary` and the tick of
// `primaryText`. The ring of the keyboard is outside with a gap of 2 px. `text`
// is the label on the right, in `text` (`textMuted` when disabled). Disabled: the box on `controlBackground` with
// a frame of `line` and the tick in `textMuted`, no opacity. The
// width is the box and the label (the box alone with no text); the height is `minHeight` or more.
CheckBox {
    id: control

    // A round box, for one choice among several (a radio button): the same
    // control, a circle with a dot instead of a square with a tick.
    property bool round: false
    // The least height; the text and the paddings may make it more.
    property real minHeight: Roost.theme.controlHeight

    implicitHeight: Math.max(control.minHeight, implicitContentHeight + topPadding + bottomPadding, control.indicator.implicitHeight)
    font: Roost.theme.rowFont
    // The right edge stays on the row's line; the left keeps room for the ring and a hit target of 24.
    padding: 0
    leftPadding: 2 + Roost.theme.cursorRingWidth
    spacing: control.text !== "" ? 8 : 0
    Accessible.name: control.text
    Accessible.role: control.round ? Accessible.RadioButton : Accessible.CheckBox

    indicator: Rectangle {
        x: control.leftPadding
        y: (control.height - height) / 2
        implicitWidth: Math.round(20 * Roost.theme.fontScale)
        implicitHeight: Math.round(20 * Roost.theme.fontScale)
        radius: control.round ? width / 2 : Roost.theme.radiusSmall
        color: !control.enabled ? Roost.theme.controlBackground : control.checked ? Roost.theme.primary : Roost.theme.inputBackground
        border.width: 1
        border.color: !control.enabled ? Roost.theme.line : control.checked ? color : Roost.theme.textMuted

        // Tabler Icons, icons/outline/check.svg (THIRD_PARTY_LICENSES).
        Icon {
            objectName: "checkMark"
            anchors.centerIn: parent
            visible: control.checked && !control.round
            size: Math.round(14 * Roost.theme.fontScale)
            color: control.enabled ? Roost.theme.primaryText : Roost.theme.textMuted
            paths: '<path d="M5 12l5 5l10 -10"/>'
        }

        Rectangle {
            objectName: "radioDot"
            anchors.centerIn: parent
            visible: control.checked && control.round
            width: Math.round(8 * Roost.theme.fontScale)
            height: width
            radius: width / 2
            color: control.enabled ? Roost.theme.primaryText : Roost.theme.textMuted
        }

        Rectangle {
            objectName: "focusRing"
            anchors.fill: parent
            anchors.margins: -(2 + Roost.theme.cursorRingWidth)
            visible: control.visualFocus
            radius: control.round ? width / 2 : Roost.theme.radiusSmall + 2 + Roost.theme.cursorRingWidth
            color: "transparent"
            border.width: Roost.theme.cursorRingWidth
            border.color: Roost.theme.focus
        }
    }

    contentItem: Text {
        text: control.text
        font: control.font
        color: control.enabled ? Roost.theme.text : Roost.theme.textMuted
        verticalAlignment: Text.AlignVCenter
        leftPadding: control.indicator.width + control.spacing
    }
    background: null
}
