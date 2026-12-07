import QtQuick
import QtQuick.Controls
import Roost.Api

// The field in the middle of the top strip of the window (design.md §16, "Поле
// палитры"), in the spirit of the Command Center of VS Code: it reads "Search
// sessions", and a click on it opens the palette (CommandPalette.qml), where
// plain text searches the sessions and ">" lists the commands. It is a button
// that looks like a field, not a text input: the text is typed in the palette.
// Light style as ToolbarButton, derived with no mockup (design.md §18): the
// `inputBackground` of the fields under a hairline of `line`, `radiusControl`,
// `hoverBackground` under the mouse, the ring of the focus outside with a gap
// of 2 px.
Button {
    id: control

    // The key of the command shell.palette in the window's keymap table, "" if
    // it has none on this platform; the tooltip shows it (design.md §19, "Где
    // искать команду").
    property string key: ""

    objectName: "commandCenter"
    text: "Search sessions"
    // The reader of the screen hears what the field does, not only its hint.
    Accessible.name: "Search sessions and commands"
    Accessible.description: "Opens the command palette. Type > for commands"
    // A click leaves the keyboard where it was (the palette gives it back
    // there when it closes); Tab reaches the field.
    focusPolicy: Qt.TabFocus
    implicitHeight: 34
    implicitWidth: 440
    leftPadding: 12
    rightPadding: 12
    font: Roost.theme.rowFont
    ToolTip.visible: hovered && key !== ""
    ToolTip.delay: 600
    ToolTip.text: key

    contentItem: Row {
        spacing: 8

        Text {
            objectName: "commandCenterIcon"
            anchors.verticalCenter: parent.verticalCenter
            text: "⌕"
            font: Roost.theme.headingFont
            color: Roost.theme.textMuted
        }

        Text {
            objectName: "commandCenterText"
            anchors.verticalCenter: parent.verticalCenter
            width: Math.max(0, control.availableWidth - x)
            text: control.text
            font: control.font
            elide: Text.ElideRight
            color: control.hovered ? Roost.theme.textSecondary : Roost.theme.textMuted
        }
    }

    background: Rectangle {
        radius: Roost.theme.radiusControl
        color: control.hovered || control.down ? Roost.theme.hoverBackground : Roost.theme.inputBackground
        border.width: 1
        border.color: Roost.theme.line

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
