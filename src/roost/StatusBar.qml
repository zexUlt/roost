import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Roost.Api

// The status bar: the last row of the window (design.md §6,
// design.md §18). A `surface` bar with a hairline of `line` on top, as high as a
// line of the window's font and a margin; it is there only while a plugin
// contributes an item. `items` is what roost::StatusItems writes: a list of
// {pluginId, id, align, order, item} in the order of the bar, `item` the live
// root of the item (the loader owns it). The left ones are laid out from the
// left edge, the right ones from the right edge, each as wide as its
// `implicitWidth` and as high as the bar.
Rectangle {
    id: bar

    property var items: []
    // Mock: the state of the shell item: "none" (no shell), "hidden" (alive,
    // dock closed), "hiddenNew" (alive, closed, new output), "open".
    property string mockShell: ""
    readonly property var leftItems: items.filter(entry => entry.align === "left")
    readonly property var rightItems: items.filter(entry => entry.align === "right")
    // The room above and below a line of text, and at the ends of the bar.
    readonly property int verticalPadding: 4
    readonly property int horizontalPadding: 8

    visible: items.length > 0 || mockShell !== ""
    color: Roost.theme.surface
    implicitHeight: 1 + probe.implicitHeight + 2 * verticalPadding
    Layout.fillWidth: true
    Layout.minimumHeight: visible ? implicitHeight : 0
    Layout.preferredHeight: visible ? implicitHeight : 0
    Layout.maximumHeight: visible ? implicitHeight : 0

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

        // Mock: the item of the shell, left of the log item (as the first of the
        // right ones). An icon `>_` of Tabler Icons (terminal) in a button as
        // the log item's: `hoverBackground` plate while the dock is open.
        Item {
            id: shellItem

            objectName: "shellStatusItem"
            visible: bar.mockShell !== ""
            Layout.fillHeight: true
            implicitWidth: 34
            readonly property bool open: bar.mockShell === "open"
            readonly property color shown: open ? Roost.theme.accent : bar.mockShell === "none" ? Roost.theme.textMuted : Roost.theme.textSecondary
            readonly property string svg: '<svg xmlns="http://www.w3.org/2000/svg" width="24" height="24" viewBox="0 0 24 24" fill="none" stroke="rgb(' + Math.round(shown.r * 255) + "," + Math.round(shown.g * 255) + "," + Math.round(shown.b * 255) + ')" stroke-width="2" stroke-linecap="round" stroke-linejoin="round"><path d="M5 7l5 5l-5 5"/><path d="M12 19l7 0"/></svg>'

            Rectangle {
                anchors.fill: parent
                anchors.topMargin: 2
                anchors.bottomMargin: 2
                radius: Roost.theme.radiusControl
                color: Roost.theme.hoverBackground
                visible: shellItem.open
            }

            Image {
                id: shellIcon

                anchors.centerIn: parent
                width: 14
                height: 14
                source: "data:image/svg+xml;utf8," + encodeURIComponent(shellItem.svg)
                sourceSize: Qt.size(28, 28)
            }

            // A dot at the icon: the shell lives while its dock is closed
            // (`stateWorking`); `accent` when it printed since (as the unread
            // dot of the list).
            Rectangle {
                objectName: "shellStatusDot"
                visible: bar.mockShell === "hidden" || bar.mockShell === "hiddenNew"
                width: 6
                height: 6
                radius: 3
                x: shellIcon.x + shellIcon.width - 2
                y: shellIcon.y - 3
                color: bar.mockShell === "hiddenNew" ? Roost.theme.accent : Roost.theme.stateWorking
            }
        }

        // Mock: the log item as LogStatus.qml draws it at zero (the window of
        // this test has no logs plugin): two icons and `0 0` in `textMuted`.
        Row {
            objectName: "mockLogItem"
            visible: bar.mockShell !== "" && bar.rightItems.length === 0
            Layout.alignment: Qt.AlignVCenter
            spacing: 10

            Repeater {
                model: ['<path d="M3 12a9 9 0 1 0 18 0a9 9 0 1 0 -18 0"/><path d="M10 10l4 4m0 -4l-4 4"/>', '<path d="M12 9v4"/><path d="M10.363 3.591l-8.106 13.534a1.914 1.914 0 0 0 1.636 2.871h16.214a1.914 1.914 0 0 0 1.636 -2.87l-8.106 -13.536a1.914 1.914 0 0 0 -3.274 0"/><path d="M12 16h.01"/>']

                delegate: Row {
                    required property string modelData

                    spacing: 4

                    Image {
                        width: 14
                        height: 14
                        sourceSize: Qt.size(28, 28)
                        source: "data:image/svg+xml;utf8," + encodeURIComponent('<svg xmlns="http://www.w3.org/2000/svg" width="24" height="24" viewBox="0 0 24 24" fill="none" stroke="rgb(' + Math.round(Roost.theme.textMuted.r * 255) + "," + Math.round(Roost.theme.textMuted.g * 255) + "," + Math.round(Roost.theme.textMuted.b * 255) + ')" stroke-width="2" stroke-linecap="round" stroke-linejoin="round">' + modelData + "</svg>")
                    }

                    Label {
                        text: "0"
                        color: Roost.theme.textMuted
                    }
                }
            }
        }

        Repeater {
            model: bar.rightItems

            delegate: StatusItemHost {}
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
