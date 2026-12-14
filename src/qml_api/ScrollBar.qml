import QtQuick
import QtQuick.Controls as C

// The one scroll bar of the window (21-ui.md, "Полоса прокрутки"): width 6, the
// handle `textMuted`, `textSecondary` while it is dragged, no opacity for a
// state. It is visible all the time while the content does not fit (a bar that
// shows only on a move does not say there is more below), and it takes no
// focus: the keys stay with the list. Use it as `ScrollBar.vertical:
// ScrollBar {}` of a Flickable, ListView or ScrollView.
C.ScrollBar {
    id: control

    implicitWidth: 6
    padding: 0
    focusPolicy: Qt.NoFocus
    policy: control.size < 1 ? C.ScrollBar.AlwaysOn : C.ScrollBar.AlwaysOff

    contentItem: Rectangle {
        implicitWidth: 6
        implicitHeight: 6
        radius: 3
        color: control.pressed ? Roost.theme.textSecondary : Roost.theme.textMuted
    }
    // The track is empty: the handle lies on the content.
    background: null
}
