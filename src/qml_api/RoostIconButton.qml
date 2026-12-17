import QtQuick

// A button of a picture only (21-ui.md, "Иконки", "Кнопка только со значком"):
// a quiet RoostButton with an `Icon` in the middle, 28 by 28 unless the owner
// gives another size. `tip` is its name and its tooltip, the key of the
// command goes in `key`. The picture is `iconSize` logical pixels, as a
// control asks (16); it is `textSecondary`, under the mouse `text`, off
// `textMuted`. The `Icon` is `<objectName>Icon`.
RoostButton {
    id: control

    // The inside of the 24 by 24 <svg> of a Tabler icon (see Icon).
    property string paths: ""
    property real iconSize: 16
    // A colour that the picture takes while the button is on; null for the
    // usual one.
    property var tint: null

    variant: "quiet"
    // Grows with a picture that grows with the font.
    implicitWidth: Math.max(Roost.theme.iconButtonSize, control.iconSize + 12)
    minHeight: control.implicitWidth
    leftPadding: 0
    rightPadding: 0

    contentItem: Item {
        Icon {
            objectName: control.objectName + "Icon"
            anchors.centerIn: parent
            size: control.iconSize
            color: !control.enabled ? Roost.theme.textMuted : control.tint !== null ? control.tint : control.isPrimary ? Roost.theme.primaryText : control.hovered ? Roost.theme.text : Roost.theme.textSecondary
            paths: control.paths
        }
    }
}
