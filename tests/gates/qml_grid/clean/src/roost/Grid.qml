import QtQuick

Column {
    spacing: 8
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
    Row { spacing: 8; leftPadding: 4 }
    Item { anchors.margins: 4 }
    Item { anchors.margins: 4 /* a gap */ }
}
