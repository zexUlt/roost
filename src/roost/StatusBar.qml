import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Roost.Api

// The status bar: the last row of the window (design.md §6,
// design.md §18). A `surface` bar with a hairline of `line` on top, as high as a
// line of the window's font and a margin; it is always there. `items` is what
// roost::StatusItems writes: a list of
// {pluginId, id, align, order, item} in the order of the bar, `item` the live
// root of the item (the loader owns it). The left ones are laid out from the
// left edge, the right ones from the right edge, each as wide as its
// `implicitWidth` and as high as the bar. The button of the shell area (`>_`)
// is the bar's own and is always there, before the right items: `shellOpen`,
// `shellRunning` and `shellUnseen` are what the window says of the area, and a
// click is `shellToggled`.
Rectangle {
    id: bar

    property var items: []
    property bool shellOpen: false
    property bool shellRunning: false
    property bool shellUnseen: false
    // The key of terminal.toggleShell, for the tooltip of the button.
    property string shellKey: ""
    signal shellToggled
    readonly property var leftItems: items.filter(entry => entry.align === "left")
    readonly property var rightItems: items.filter(entry => entry.align === "right")
    // The room above and below a line of text, and at the ends of the bar.
    readonly property int verticalPadding: Roost.theme.spaceSmall
    readonly property int horizontalPadding: Roost.theme.space

    color: Roost.theme.surface
    implicitHeight: 1 + probe.implicitHeight + 2 * verticalPadding
    Layout.fillWidth: true
    Layout.minimumHeight: implicitHeight
    Layout.preferredHeight: implicitHeight
    Layout.maximumHeight: implicitHeight

    // The window's font gives the height: a Label has it, a Rectangle has none.
    Label {
        id: probe

        visible: false
        text: "Ag"
    }

    Rectangle {
        objectName: "statusBarLine"
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        height: 1
        color: Roost.theme.line
    }

    RowLayout {
        anchors.fill: parent
        anchors.topMargin: 1
        anchors.leftMargin: bar.horizontalPadding
        anchors.rightMargin: bar.horizontalPadding
        spacing: 12

        Repeater {
            model: bar.leftItems

            delegate: StatusItemHost {}
        }

        Item {
            Layout.fillWidth: true
        }

        ShellButton {}

        Repeater {
            model: bar.rightItems

            delegate: StatusItemHost {}
        }
    }

    // The `>_` button: grey while no shell runs, in the accent while
    // one does, with a dot while the area is hidden and the shell wrote
    // something. An `Icon` (Tabler Icons, icons/outline/terminal-2.svg,
    // THIRD_PARTY_LICENSES).
    component ShellButton: RoostButton {
        id: button

        readonly property color tint: bar.shellRunning ? Roost.theme.accent : Roost.theme.textMuted
        readonly property string paths: '<path d="M8 9l3 3l-3 3"/><path d="M13 15l3 0"/>'

        objectName: "shellStatusButton"
        variant: "quiet"
        Layout.fillHeight: true
        implicitWidth: 32
        padding: 0
        // A click leaves the keyboard where it is.
        focusPolicy: Qt.NoFocus
        tip: "Shell"
        key: bar.shellKey
        Accessible.name: bar.shellRunning ? (bar.shellUnseen ? "Shell: running, has new output" : "Shell: running") : "Shell"
        onClicked: bar.shellToggled()

        contentItem: Item {
            Icon {
                objectName: "shellStatusIcon"
                anchors.centerIn: parent
                color: button.tint
                paths: button.paths
            }

            Rectangle {
                objectName: "shellStatusDot"
                visible: bar.shellUnseen
                width: 6
                height: 6
                radius: 3
                color: Roost.theme.accent
                anchors.right: parent.horizontalCenter
                anchors.rightMargin: -11 // grid-exception: the dot sits on the corner of its icon
                anchors.top: parent.top
                anchors.topMargin: Roost.theme.spaceSmall
            }
        }

        background: Rectangle {
            anchors.fill: parent
            anchors.topMargin: 2
            anchors.bottomMargin: 2
            radius: Roost.theme.radiusControl
            color: bar.shellRunning && bar.shellOpen ? Roost.theme.accentTint : Roost.theme.hoverBackground
            visible: button.hovered || bar.shellOpen
        }
    }

    // The place of one item in a row: as wide as the item asks for.
    component StatusItemHost: Item {
        id: host

        required property var modelData
        property Item page: modelData.item

        function attach() {
            if (page === null) {
                return;
            }
            page.parent = host;
            page.anchors.fill = host;
        }

        objectName: "statusItemHost"
        Layout.fillHeight: true
        // An item cannot draw over its neighbours or the window.
        clip: true
        implicitWidth: page ? page.implicitWidth : 0
        onPageChanged: attach()
        Component.onCompleted: attach()
        // The loader deletes the item; not with this host.
        Component.onDestruction: {
            if (page !== null) {
                page.parent = null;
            }
        }
    }
}
