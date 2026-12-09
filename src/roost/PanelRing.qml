import QtQuick
import Roost.Api

// The ring of the focus of a panel (design.md §18): `focusRingWidth` wide, of
// the colour `focus`, outside the frame of its parent, which it hugs (`inside`:
// within the frame, over its edge, where nothing may be cut off). A card
// (PanelCard.qml) and the bottom area (BottomPanelArea.qml) show the keyboard
// with this one item. The caller sets `visible`.
Rectangle {
    // The radius of the corners of the frame inside the ring.
    property real frameRadius: Roost.theme.radiusCard

    anchors.fill: parent
    // The ring lies within the frame, not around it.
    property bool inside: false

    anchors.margins: inside ? 0 : -Roost.theme.focusRingWidth
    radius: inside ? frameRadius : frameRadius + Roost.theme.focusRingWidth
    color: "transparent"
    border.width: Roost.theme.focusRingWidth
    border.color: Roost.theme.focus
}
