import QtQuick
import Roost.Api

// The ring of the focus of a panel (design.md §18): `focusRingWidth` wide, of
// the colour `focus`, outside the frame of its parent, which it hugs. A card
// (PanelCard.qml) and the bottom area (BottomPanelArea.qml) show the keyboard
// with this one item. The caller sets `visible`.
Rectangle {
    // The radius of the corners of the frame inside the ring.
    property real frameRadius: Roost.theme.radiusCard

    anchors.fill: parent
    anchors.margins: -Roost.theme.focusRingWidth
    radius: frameRadius + Roost.theme.focusRingWidth
    color: "transparent"
    border.width: Roost.theme.focusRingWidth
    border.color: Roost.theme.focus
}
