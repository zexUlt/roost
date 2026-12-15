import QtQuick

// The one button that hides and shows the session lists of the window
// (06-panels.md, "Скрыть и показать списки"): in the head of a list it hides
// them, in the strip they collapse into (LayoutView) it shows them. Same icon
// (Tabler Icons, icons/outline/layout-sidebar.svg, THIRD_PARTY_LICENSES), same
// look; only the words differ. It runs `layout.toggleLists` as a person's
// command and has no state: `listsShown` only says which way it works.
//
// A RoostIconButton 34 by 34; Tab reaches it, a click does not take the
// keyboard from where it was (the terminal keeps its input).
RoostIconButton {
    id: control

    // The lists are shown: the button hides them; otherwise it shows them.
    property bool listsShown: true

    implicitWidth: Roost.theme.controlHeight
    minHeight: Roost.theme.controlHeight
    tip: control.listsShown ? "Hide lists" : "Show lists"
    focusPolicy: Qt.TabFocus
    paths: '<path d="M4 4m0 2a2 2 0 0 1 2 -2h12a2 2 0 0 1 2 2v12a2 2 0 0 1 -2 2h-12a2 2 0 0 1 -2 -2z"/><path d="M9 4l0 16"/>'

    onClicked: {
        if (Roost.commands !== null) {
            Roost.commands.runByPerson("layout.toggleLists");
        }
    }
}
