import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Roost.Api

// The status bar: the last row of the window (docs/design/06-panels.md,
// 18-style.md). A `surface` bar with a hairline of `line` on top, as high as a
// line of the window's font and a margin; it is there only while a plugin
// contributes an item. `items` is what roost::StatusItems writes: a list of
// {pluginId, id, align, order, item} in the order of the bar, `item` the live
// root of the item (the loader owns it). The left ones are laid out from the
// left edge, the right ones from the right edge, each as wide as its
// `implicitWidth` and as high as the bar.
Rectangle {
    id: bar

    property var items: []
    readonly property var leftItems: items.filter(entry => entry.align === "left")
    readonly property var rightItems: items.filter(entry => entry.align === "right")
    // The room above and below a line of text, and at the ends of the bar.
    readonly property int verticalPadding: 4
    readonly property int horizontalPadding: 8

    visible: items.length > 0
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
