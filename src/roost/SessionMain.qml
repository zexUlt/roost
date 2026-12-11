import QtQuick
import Roost.Api

// The window of `roost --session` (design.md §13 M3, a developer mode): one
// terminal that fills it, with no plugins. main.cpp finds
// the terminal by its objectName, wires it to one session of roostd
// (SingleSession) and exits when the session ends or fails to open.
Window {
    width: 960
    height: 600
    visible: true
    title: "roost"
    color: Roost.theme.windowBackground

    TerminalItem {
        objectName: "terminal"
        anchors.fill: parent
        focus: true
        font: Roost.theme.terminalFont
        optionAsAlt: Roost.theme.terminalOptionAsAlt
        Component.onCompleted: forceActiveFocus()
    }
}
