import QtQuick
import Roost.Api
import RoostSessionStats

// The panel of the plugin: how many sessions are in each state, and all of
// them. The numbers come from the type SessionStats of the module, which the
// library of the plugin keeps up to date. Every colour is a token of the theme.
Item {
    id: root

    // The window writes the id of the plugin here before the panel is shown.
    property string pluginId
    property alias total: stats.total
    property alias counts: stats.counts

    SessionStats {
        id: stats
    }

    Rectangle {
        anchors.fill: parent
        color: Roost.theme.panelBackground
    }

    Column {
        anchors.fill: parent
        anchors.margins: 12
        spacing: 6

        Text {
            objectName: "totalText"
            text: "Sessions: " + stats.total
            font.pixelSize: 16
            font.weight: Font.DemiBold
            color: Roost.theme.textStrong
        }

        Repeater {
            model: Object.keys(stats.counts).sort()

            Text {
                required property string modelData

                objectName: "stateRow"
                text: modelData + ": " + stats.counts[modelData]
                color: modelData === "working" ? Roost.theme.stateWorking : modelData === "blocked" ? Roost.theme.stateBlocked : modelData === "failed" ? Roost.theme.stateFailed : Roost.theme.textSecondary
            }
        }
    }
}
