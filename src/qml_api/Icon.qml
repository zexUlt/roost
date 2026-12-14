import QtQuick

// The one icon of the window (21-ui.md, "Иконки"): a Tabler Icons picture
// (THIRD_PARTY_LICENSES) of strokes, `paths` being the inside of its 24 by 24
// <svg>. The SVG is made here with the colour in it (QtQuick.Effects, which
// would tint a file, is not in the Linux package), so it follows the theme;
// the raster has a pixel for every device pixel: a sourceSize in logical
// pixels is rasterised once and stretched, which is blurry above a ratio of 1.
//
// `color` is a text token of the caller (`textSecondary`, under the mouse
// `text`, off `textMuted`, with a meaning `error` or `warning`). `size` is
// logical pixels (16 in a control, 14 in the status bar, 24 in a callout). The
// item is `size` square: in a layout it takes that, in a Button it is the
// contentItem or sits in it with `anchors.centerIn`. A button of the icon only
// needs its own tip and Accessible.name: the icon has none.
Item {
    id: icon

    property string paths: ""
    property color color: Roost.theme.textSecondary
    property real size: 16

    // What the Image makes of it, for tests and callers that wait for it.
    readonly property alias status: picture.status
    readonly property alias sourceSize: picture.sourceSize
    readonly property string svg: '<svg xmlns="http://www.w3.org/2000/svg" width="24" height="24" viewBox="0 0 24 24" fill="none" stroke="rgb(' + Math.round(color.r * 255) + "," + Math.round(color.g * 255) + "," + Math.round(color.b * 255) + ')" stroke-opacity="' + color.a + '" stroke-width="2" stroke-linecap="round" stroke-linejoin="round">' + paths + "</svg>"

    implicitWidth: size
    implicitHeight: size
    Accessible.ignored: true

    Image {
        id: picture

        anchors.fill: parent
        source: "data:image/svg+xml;utf8," + encodeURIComponent(icon.svg)
        sourceSize: Qt.size(icon.size * Screen.devicePixelRatio, icon.size * Screen.devicePixelRatio)
        fillMode: Image.PreserveAspectFit
    }
}
