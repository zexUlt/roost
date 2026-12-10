import QtQuick
import Roost.Api

// A card of the window (design.md §18): a square `surface` on the canvas of
// the window, flush with its neighbours; the one line between two cards is the
// divider of the split (SplitNode.qml). What is put in it (`content`) fills the
// card. A panel that paints a square (the terminal) keeps
// `Roost.theme.cornerInset` from the edge, under the ring. The focus ring is
// drawn inside the card, over its edge, `focusRingWidth` wide: outside it
// would lie on the neighbour.
//
// A card with `bare` set draws nothing: whatever lies on a page of a tab
// stack, a panel, a split or another stack, sits in the card of the stack.
Item {
    id: card

    // Whether the ring of the focus is drawn around the card.
    property bool focused: false
    // A card that draws nothing (see above).
    property bool bare: false
    default property alias content: contentArea.data

    Rectangle {
        objectName: "panelCardFace"
        anchors.fill: parent
        visible: !card.bare
        color: Roost.theme.surface
    }

    Item {
        id: contentArea

        anchors.fill: parent
    }

    // Inside the card, over its edge.
    PanelRing {
        inside: true
        frameRadius: 0
        objectName: "panelCardRing"
        visible: card.focused && !card.bare
    }
}
