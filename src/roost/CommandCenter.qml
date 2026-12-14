import QtQuick
import QtQuick.Controls
import Roost.Api

// The field in the middle of the top strip of the window (design.md §16, "Поле
// палитры"), in the spirit of the Command Center of VS Code: it reads "Search
// sessions" (the list has no search of its own), and a click or Enter on it opens the palette
// (CommandPalette.qml), where plain text searches the sessions and ">" lists
// the commands; where no list can open a session it reads "Search commands",
// for that is all the palette has then. It is a button that looks like a field, not a text input: the
// text is typed in the palette. As high as its text and the step of
// the rows (`rowGap` + 2 above and below), so the strip is thin.
// Light style as ToolbarButton, derived with no mockup (design.md §18): the
// `inputBackground` of the fields under a hairline of `line`, `radiusControl`,
// `hoverBackground` under the mouse, the ring of the focus outside with a gap
// of 2 px.
Button {
    id: control

    // The key of the command shell.palette in the window's keymap table, "" if
    // it has none on this platform; the tooltip shows it (design.md §19, "Где
    // искать команду"). The key opens the palette with ">" typed: the tooltip
    // says it is for the commands.
    property string key: ""
    // A sessions list can open a session: the palette searches them too.
    property bool sessions: true

    objectName: "commandCenter"
    text: sessions ? "Search sessions" : "Search commands"
    // The reader of the screen hears what the field does, not only its hint.
    Accessible.name: sessions ? "Search sessions and commands" : "Search commands"
    Accessible.description: sessions ? "Opens the command palette. Type > for commands" : "Opens the command palette"
    // A click leaves the keyboard where it was (the palette gives it back
    // there when it closes); Tab reaches the field. Space opens it as for any
    // button, and Enter too, for it looks like a field.
    focusPolicy: Qt.TabFocus
    Keys.onReturnPressed: clicked()
    Keys.onEnterPressed: clicked()
    // The height the field had with a glyph of the heading font in it; the
    // 16 px icon and the row font alone would make it lower.
    FontMetrics {
        id: headingMetrics
        font: Roost.theme.headingFont
    }
    implicitHeight: Math.max(contentItem.implicitHeight, headingMetrics.height) + topPadding + bottomPadding
    implicitWidth: 600
    topPadding: Roost.theme.rowGap + 2
    bottomPadding: Roost.theme.rowGap + 2
    leftPadding: 12
    rightPadding: 12
    font: Roost.theme.rowFont
    ToolTip.visible: hovered
    ToolTip.delay: 600
    ToolTip.text: key === "" ? text : text + " · " + key + (sessions ? " commands" : "")

    contentItem: Row {
        spacing: 8

        // Tabler Icons, icons/outline/search.svg (THIRD_PARTY_LICENSES).
        Icon {
            objectName: "commandCenterIcon"
            anchors.verticalCenter: parent.verticalCenter
            color: control.hovered ? Roost.theme.textSecondary : Roost.theme.textMuted
            paths: '<path d="M3 10a7 7 0 1 0 14 0a7 7 0 1 0 -14 0"/><path d="M21 21l-6 -6"/>'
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
        color: control.down ? Roost.theme.pressedBackground : control.hovered ? Roost.theme.hoverBackground : Roost.theme.inputBackground
        border.width: 1
        border.color: Roost.theme.controlBorder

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
