import QtQuick
import QtQuick.Controls
import Roost.Api
import NativeTemplate

// The panel of the template: shows the id of its plugin and whether the window
// is connected to roostd. Replace the content; keep the root an Item.
Item {
    id: root

    // The window writes the id of the plugin here before the panel is shown,
    // so the panel never names its plugin itself.
    property string pluginId
    // The title of the panel in the header of the window; without it the
    // header shows the id of the panel.
    readonly property string panelTitle: "Hello"

    // The C++ type of the module of this plugin.
    Hello {
        id: hello
    }

    Column {
        anchors.centerIn: parent
        spacing: Roost.theme.space

        Label {
            objectName: "pluginIdText"
            anchors.horizontalCenter: parent.horizontalCenter
            text: "Plugin " + root.pluginId
            font.pixelSize: 20
            color: Roost.theme.text
        }

        Label {
            objectName: "connectionText"
            anchors.horizontalCenter: parent.horizontalCenter
            text: Roost.connected ? "connected to roostd" : "not connected"
            color: Roost.theme.textSecondary
        }
    }
}
