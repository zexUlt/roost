import QtQuick
import QtQuick.Controls
import Roost.Api

// The status item of the keep-awake plugin (contributes.statusItems, design.md
// §6): the word "Awake" while the backend holds the computer awake, nothing
// otherwise (no width, no place in the bar). It reads `state.holding` of the
// document of its plugin, which the backend writes, and follows store.changed.
Item {
    id: root

    // Set by the window before Component.onCompleted.
    property string pluginId
    property bool holding: false

    implicitWidth: holding ? label.implicitWidth + 12 : 0

    function showDocument(document) {
        holding = !!document && typeof document.state === "object" && document.state !== null && document.state.holding === true;
    }

    Component.onCompleted: Roost.store.get(pluginId, (error, result) => {
        if (!error) {
            showDocument(result.document);
        }
    })

    Label {
        id: label

        objectName: "keepAwakeMark"
        anchors.centerIn: parent
        visible: root.holding
        text: "Awake"
        font: Roost.theme.metaFont
        color: Roost.theme.textSecondary
        Accessible.name: "Keeping the computer awake while a session works"
    }

    Connections {
        target: Roost.store

        function onChanged(plugin, document) {
            if (plugin === root.pluginId) {
                root.showDocument(document);
            }
        }
    }
}
