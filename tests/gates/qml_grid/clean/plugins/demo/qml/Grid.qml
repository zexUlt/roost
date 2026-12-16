import QtQuick

Column {
    spacing: Roost.theme.space
    padding: 0
    topPadding: 24
    anchors.leftMargin: -12
    anchors.margins: 1
    Layout.rightMargin: 2
    spacing: Roost.theme.space
    bottomPadding: Roost.theme.panelPadding + 6
    leftPadding: 39 // grid-exception: 18-style.md, an icon in the field
    readonly property real rowGap: 3
    text: "spacing: 6"
    Row { spacing: Roost.theme.space; leftPadding: Roost.theme.spaceSmall }
    Item { anchors.margins: Roost.theme.spaceSmall }
    Item { anchors.margins: -Roost.theme.spaceSmall /* a gap */ }
    anchors.topMargin: 8 // grid-exception: 18-style.md, a test of the marker
}
