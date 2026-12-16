import QtQuick
import QtQuick.Controls

// The one text field of the window and the plugins (21-ui.md, "Контролы"): 38
// high, a hairline of `controlBorder`, which the ring of the focus replaces
// while it has the keyboard. The field has the width its owner gives it; the
// height is `minHeight` or more, as the text asks: the control that makes the
// height follow the font changes `minHeight`, not this file's layout (a bar of
// filters sets 28 and no vertical padding). The name for the assistive
// technology is `label`, else the placeholder. Disabled: `controlBackground`,
// a frame of `line`, the text in `textMuted`, no opacity.
TextField {
    id: control

    // The name of the field for the assistive technology.
    property string label: ""
    // The least height; the text and the paddings may make it more.
    property real minHeight: Roost.theme.fieldHeight

    implicitHeight: Math.max(control.minHeight, control.contentHeight + control.topPadding + control.bottomPadding)
    leftPadding: 12
    rightPadding: 12
    font: Roost.theme.uiFont
    color: control.enabled ? Roost.theme.text : Roost.theme.textMuted
    placeholderTextColor: Roost.theme.textMuted
    selectionColor: Roost.theme.selection
    selectedTextColor: Roost.theme.textStrong
    Accessible.role: Accessible.EditableText
    Accessible.name: control.label !== "" ? control.label : control.placeholderText

    background: Rectangle {
        radius: Roost.theme.radiusControl
        color: control.enabled ? Roost.theme.inputBackground : Roost.theme.controlBackground
        border.width: control.activeFocus ? Roost.theme.cursorRingWidth : 1
        border.color: control.activeFocus ? Roost.theme.focus : (control.enabled ? Roost.theme.controlBorder : Roost.theme.line)
    }
}
