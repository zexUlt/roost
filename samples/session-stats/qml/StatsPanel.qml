import QtQuick
import Roost.Api
import RoostSessionStats

// The panel of the plugin: how many sessions are in each state, and all of
// them; until the list is answered it says so instead of numbers, and it names
// the agents whose sessions are not counted. The numbers come from the type
// SessionStats of the module, which the library of the plugin keeps up to date.
// Every colour is a token of the theme.
Item {
    id: root

    // The window writes the id of the plugin here before the panel is shown.
    property string pluginId
    // The title of the panel in the header of the window.
    readonly property string panelTitle: "Session stats"
    property alias total: stats.total
    property alias counts: stats.counts
    property alias loaded: stats.loaded
    property alias unavailable: stats.unavailable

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
        spacing: Roost.theme.space

        Text {
            objectName: "totalText"
            text: stats.loaded ? "Sessions: " + stats.total : "Sessions: unknown"
            font: Roost.theme.rowFont
            color: Roost.theme.textStrong
        }

        Repeater {
            model: stats.loaded ? Object.keys(stats.counts).sort() : []

            Text {
                required property string modelData

                objectName: "stateRow"
                text: modelData + ": " + stats.counts[modelData]
                color: modelData === "working" ? Roost.theme.stateWorking : modelData === "blocked" ? Roost.theme.stateBlocked : modelData === "failed" ? Roost.theme.stateFailed : Roost.theme.textSecondary
            }
        }

        Text {
            objectName: "unavailableText"
            visible: stats.unavailable.length > 0
            text: "Not counted, no answer: " + stats.unavailable.join(", ")
            color: Roost.theme.stateFailed
        }
    }
}
