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

    variant: "quiet"
    implicitWidth: Roost.theme.iconButtonSize
    minHeight: Roost.theme.iconButtonSize
    leftPadding: 0
    rightPadding: 0

    contentItem: Item {
        Icon {
            objectName: control.objectName + "Icon"
            anchors.centerIn: parent
            size: control.iconSize
            color: !control.enabled ? Roost.theme.textMuted : control.hovered ? Roost.theme.text : Roost.theme.textSecondary
            paths: control.paths
        }
    }
}
