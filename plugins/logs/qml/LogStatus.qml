import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Roost.Api

// The status item of the log plugin (contributes.statusItems, design.md §6,
// "Журнал: панель и строка состояния"): the warnings and the errors that the
// user has not seen, a triangle and a circle of Tabler Icons
// (THIRD_PARTY_LICENSES) with the number of each, from Roost.logs. A click
// opens the log panel, or closes it when it is the one on screen. The icon and
// the number have the colour of their level while there is something to see
// (`warning`, `error`) and `textMuted` at zero.
//
// It also gives the command logs.togglePanel its handler (the manifest
// declares the command, its key and its place in the palette): the item is
// always in the window, and the panel is made at its first opening. The
// handler stays here, not in the shell: it opens a panel of this plugin, and a
// window without the item (a test window) has no panel area to open it in
// either.
Item {
    id: root

    // Set by the window before Component.onCompleted.
    property string pluginId
    // The full id of the panel (`<plugin id>.<panel id>`).
    readonly property string panelId: "logs.log"
    readonly property int warnings: Roost.logs.warnings
    readonly property int errors: Roost.logs.errors
    readonly property bool panelOpen: Roost.bottomPanel.current === panelId

    function toggle() {
        Roost.bottomPanel.toggle(panelId);
    }

    // The command: opens the panel and gives it the keyboard, or closes it (the
    // layout takes the keyboard back, Main.qml). A click on the item does not
    // move the keyboard: a press of the pointer leaves it where it is.
    function toggleByCommand() {
        const opening = !panelOpen;
        toggle();
        if (opening && panelOpen) {
            Qt.callLater(takeKeyboard);
        }
    }

    // The panel is made by the window and put into the bottom area, which this
    // item does not own: it is found in the tree of the window by its name.
    function takeKeyboard() {
        const panel = find(root.Window.contentItem);
        if (panel !== null) {
            panel.takeKeyboard();
        }
    }

    function find(item) {
        if (item.objectName === "logPanel") {
            return item;
        }
        for (const child of item.children) {
            const found = find(child);
            if (found !== null) {
                return found;
            }
        }
        return null;
    }

    implicitWidth: button.implicitWidth

    Component.onCompleted: {
        if (Roost.commands !== null) {
            Roost.commands.registerCommand("logs.togglePanel", () => root.toggleByCommand());
        }
    }

    MouseArea {
        id: button

        objectName: "logStatusButton"
        anchors.fill: parent
        implicitWidth: row.implicitWidth + 12
        hoverEnabled: true
        cursorShape: Qt.PointingHandCursor
        Accessible.role: Accessible.Button
        Accessible.name: "Log: " + root.errors + " errors, " + root.warnings + " warnings"
        onClicked: root.toggle()

        Rectangle {
            anchors.fill: parent
            anchors.topMargin: 2
            anchors.bottomMargin: 2
            radius: Roost.theme.radiusControl
            color: Roost.theme.hoverBackground
            visible: button.containsMouse || root.panelOpen
        }

        RowLayout {
            id: row

            anchors.centerIn: parent
            spacing: 10

            Counter {
                objectName: "logErrorCount"
                count: root.errors
                tint: Roost.theme.error
                // Tabler Icons, icons/outline/circle-x.svg.
                paths: '<path d="M3 12a9 9 0 1 0 18 0a9 9 0 1 0 -18 0"/><path d="M10 10l4 4m0 -4l-4 4"/>'
            }

            Counter {
                objectName: "logWarningCount"
                count: root.warnings
                tint: Roost.theme.warning
                // Tabler Icons, icons/outline/alert-triangle.svg.
                paths: '<path d="M12 9v4"/><path d="M10.363 3.591l-8.106 13.534a1.914 1.914 0 0 0 1.636 2.871h16.214a1.914 1.914 0 0 0 1.636 -2.87l-8.106 -13.536a1.914 1.914 0 0 0 -3.274 0"/><path d="M12 16h.01"/>'
            }
        }
    }

    // An icon and a number. The picture is an SVG of strokes made here with
    // the colour of the theme in it, so that it follows the theme (as the
    // IconButton of the settings window: QtQuick.Effects and QtQuick.Shapes,
    // which would tint a file, are not in the Linux package). `paths` is the
    // inside of the icon's 24 by 24 <svg>.
    component Counter: RowLayout {
        id: counter

        required property int count
        required property color tint
        required property string paths
        readonly property color shown: count > 0 ? tint : Roost.theme.textMuted
        readonly property string svg: '<svg xmlns="http://www.w3.org/2000/svg" width="24" height="24" viewBox="0 0 24 24" fill="none" stroke="rgb(' + Math.round(shown.r * 255) + "," + Math.round(shown.g * 255) + "," + Math.round(shown.b * 255) + ')" stroke-opacity="' + shown.a + '" stroke-width="2" stroke-linecap="round" stroke-linejoin="round">' + paths + "</svg>"

        spacing: 4

        Image {
            objectName: "logStatusIcon"
            Layout.preferredWidth: 14
            Layout.preferredHeight: 14
            source: "data:image/svg+xml;utf8," + encodeURIComponent(counter.svg)
            sourceSize: Qt.size(14 * Screen.devicePixelRatio, 14 * Screen.devicePixelRatio)
            fillMode: Image.PreserveAspectFit
        }

        Label {
            objectName: "logStatusNumber"
            text: counter.count
            font: Roost.theme.withWeight(Roost.theme.uiFont, Roost.theme.uiFont.weight, true)
            color: counter.shown
        }
    }
}
