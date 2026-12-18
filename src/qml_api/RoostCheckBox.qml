import QtQuick
import QtQuick.Controls

// The one check box of the window and the plugins (21-ui.md, "Контролы"): a
// choice in a form that a button confirms later, and the nested settings under
// a switch; a setting that applies at once is a RoostSwitch. A square of 20,
// `radiusSmall`, a frame 1 `textMuted`; on, the fill `primary` and the tick of
// `primaryText`. The ring of the keyboard is outside with a gap of 2 px. `text`
// is the label on the right, in `text` (`textMuted` when disabled);
// `description`, if any, is under it in `metaFont` `textSecondary`. Both wrap
// by words when the owner gives the box less width than they need; the box
// stays at the first line of the label. Disabled: the box on
// `controlBackground` with a frame of `line` and the tick in `textMuted`, no
// opacity. The width is the box and the label (the box alone with no text);
// the height is `minHeight` or more.
CheckBox {
    id: control

    // A round box, for one choice among several (a radio button): the same
    // control, a circle with a dot instead of a square with a tick.
    property bool round: false
    // The least height; the text and the paddings may make it more.
    property real minHeight: Roost.theme.controlHeight
    // A second line under the label: what the choice means.
    property string description: ""

    implicitHeight: Math.max(control.minHeight, implicitContentHeight + topPadding + bottomPadding, control.indicator.implicitHeight)
    font: Roost.theme.rowFont
    // The right edge stays on the row's line; the left keeps room for the ring and a hit target of 24.
    padding: 0
    // A label of several lines keeps air from the next box; it grows with the
    // font like the box and its ring do.
    topPadding: Math.round(Roost.theme.spaceSmall * Roost.theme.fontScale)
    bottomPadding: Math.round(Roost.theme.spaceSmall * Roost.theme.fontScale)
    leftPadding: 2 + Roost.theme.cursorRingWidth
    // The gap grows with the font like the box does.
    spacing: control.text !== "" ? Math.round(Roost.theme.space * Roost.theme.fontScale) : 0
    Accessible.name: control.text
    Accessible.description: control.description
    Accessible.role: control.round ? Accessible.RadioButton : Accessible.CheckBox

    indicator: Rectangle {
        x: control.leftPadding
        // The middle of the first line of the label (the middle of the box
        // when the label is one line).
        y: control.text === "" ? (control.height - height) / 2 : control.contentItem.y + labels.y + (labelMetrics.height - height) / 2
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

    contentItem: Item {
        // The first line of the label; the box is centred on it.
        readonly property real textLeft: control.indicator.width + control.spacing

        implicitWidth: textLeft + Math.max(label.implicitWidth, note.visible ? note.implicitWidth : 0)
        implicitHeight: labels.implicitHeight

        FontMetrics {
            id: labelMetrics

            font: control.font
        }

        Column {
            id: labels

            x: parent.textLeft
            y: Math.max(0, (parent.height - height) / 2)
            width: Math.max(0, parent.width - parent.textLeft)

            Text {
                id: label

                objectName: "checkBoxLabel"
                width: parent.width
                text: control.text
                textFormat: Text.PlainText
                wrapMode: Text.Wrap
                font: control.font
                color: control.enabled ? Roost.theme.text : Roost.theme.textMuted
            }

            Text {
                id: note

                objectName: "checkBoxDescription"
                width: parent.width
                visible: text !== ""
                text: control.description
                textFormat: Text.PlainText
                wrapMode: Text.Wrap
                font: Roost.theme.metaFont
                color: control.enabled ? Roost.theme.textSecondary : Roost.theme.textMuted
            }
        }
    }
    background: null
}
