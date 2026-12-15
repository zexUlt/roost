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
    // A bar with no room (a list of height 0) would show only its handle, a dot.
    readonly property real length: vertical ? height : width
    readonly property bool inScrollView: control.vertical && parent instanceof C.ScrollView
    policy: control.size < 1 && control.length > implicitWidth ? C.ScrollBar.AlwaysOn : C.ScrollBar.AlwaysOff

    // A ScrollView lays out only the bar of its own style; this one it leaves
    // at (0, 0), a dot. It goes where the style puts its vertical bar. A
    // Flickable or ListView lays out its bar itself.
    Binding {
        target: control
        property: "x"
        value: control.parent.mirrored ? 0 : control.parent.width - control.width
        when: control.inScrollView
    }
    Binding {
        target: control
        property: "y"
        value: control.parent.topPadding
        when: control.inScrollView
    }
    Binding {
        target: control
        property: "height"
        value: control.parent.availableHeight
        when: control.inScrollView
    }

    contentItem: Rectangle {
        implicitWidth: 6
        implicitHeight: 6
        radius: 3
        color: control.pressed ? Roost.theme.textSecondary : Roost.theme.textMuted
    }
    // The track is empty: the handle lies on the content.
    background: null
}
