import QtQuick
import QtQuick.Controls

// The one button that hides and shows the session lists of the window
// (06-panels.md, "Скрыть и показать списки"): in the head of a list it hides
// them, in the strip they collapse into (LayoutView) it shows them. Same icon
// (Tabler Icons, icons/outline/layout-sidebar.svg, THIRD_PARTY_LICENSES), same
// look; only the words differ. It runs `layout.toggleLists` as a person's
// command and has no state: `listsShown` only says which way it works.
//
// Tab reaches it, a click does not take the keyboard from where it was (the
// terminal keeps its input). The icon is an SVG of strokes in the colour of the
// text (QtQuick.Effects, which would tint a file, is not in the Linux package).
Button {
    id: control

    // The lists are shown: the button hides them; otherwise it shows them.
    property bool listsShown: true
    readonly property int size: 34
    readonly property int iconSize: 16
    readonly property color iconColor: control.hovered ? Roost.theme.text : Roost.theme.textSecondary
    readonly property string svg: '<svg xmlns="http://www.w3.org/2000/svg" width="24" height="24" viewBox="0 0 24 24" fill="none" stroke="rgb(' + Math.round(iconColor.r * 255) + "," + Math.round(iconColor.g * 255) + "," + Math.round(iconColor.b * 255) + ')" stroke-opacity="' + iconColor.a + '" stroke-width="2" stroke-linecap="round" stroke-linejoin="round"><path d="M4 4m0 2a2 2 0 0 1 2 -2h12a2 2 0 0 1 2 2v12a2 2 0 0 1 -2 2h-12a2 2 0 0 1 -2 -2z"/><path d="M9 4l0 16"/></svg>'

    readonly property string iconSource: "data:image/svg+xml;utf8," + encodeURIComponent(control.svg)

    implicitWidth: control.size
    implicitHeight: control.size
    padding: 0
    text: control.listsShown ? "Hide lists" : "Show lists"
    Accessible.name: control.text
    focusPolicy: Qt.TabFocus
    ToolTip.visible: control.hovered
    ToolTip.text: control.text
    ToolTip.delay: 600

    // A Button answers Space only; Enter does the same.
    Keys.onReturnPressed: control.click()
    Keys.onEnterPressed: control.click()

    onClicked: {
        if (Roost.commands !== null) {
            Roost.commands.runByPerson("layout.toggleLists");
        }
    }

    // The picture is 16 logical pixels in the middle of the square: an Image
    // that fills the square would stretch the 16 to its size.
    contentItem: Item {
        Image {
            objectName: "listsToggleIcon"
            anchors.centerIn: parent
            width: control.iconSize
            height: control.iconSize
            source: control.iconSource
            // The raster has a pixel for every device pixel: a sourceSize in
            // logical pixels is rasterised once and stretched, which is blurry
            // at a ratio above 1.
            sourceSize: Qt.size(control.iconSize * Screen.devicePixelRatio, control.iconSize * Screen.devicePixelRatio)
            fillMode: Image.PreserveAspectFit
        }
    }

    background: Rectangle {
        radius: Roost.theme.radiusControl
        color: control.down ? Roost.theme.pressedBackground : control.hovered ? Roost.theme.hoverBackground : "transparent"
        border.width: control.visualFocus ? Roost.theme.cursorRingWidth : 0
        border.color: Roost.theme.focus
    }
}
