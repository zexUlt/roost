import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Roost.Api

// The settings page of the keep-awake plugin (contributes.settings, design.md
// §5): one switch, off by default. The backend (backend/keep_awake.hpp) holds
// the computer awake while a session works when it is on.
//
// The page reads and writes the document of its plugin: `settings.enabled` is
// the user's, written here with one store.patch and read by the backend. The
// page follows store.changed.
Item {
    id: root

    // Set by the window before Component.onCompleted.
    property string pluginId
    // Why the backend cannot hold the computer awake (state.error); empty when
    // it can.
    property string errorText: ""

    implicitHeight: column.implicitHeight

    function showDocument(document) {
        const settings = document && typeof document.settings === "object" && document.settings !== null ? document.settings : {};
        enabledSwitch.checked = settings.enabled === true;
        const state = document && typeof document.state === "object" && document.state !== null ? document.state : {};
        errorText = typeof state.error === "string" ? state.error : "";
    }

    function read() {
        Roost.store.get(pluginId, (error, result) => {
            if (!error) {
                showDocument(result.document);
            }
        });
    }

    Component.onCompleted: read()

    ColumnLayout {
        id: column

        width: parent.width
        spacing: 8

        RoostSwitch {
            id: enabledSwitch

            objectName: "enabledSwitch"
            text: "Keep the computer awake while a session works"
            onToggled: Roost.store.patch(root.pluginId, {
                "settings": {
                    "enabled": checked
                }
            }, error => root.read())
        }

        Label {
            Layout.fillWidth: true
            text: "The screen may still turn off. The computer sleeps as usual when no session works."
            font: Roost.theme.metaFont
            color: Roost.theme.textSecondary
            wrapMode: Text.Wrap
        }

        Label {
            objectName: "keepAwakeError"
            Layout.fillWidth: true
            visible: root.errorText !== ""
            text: "Cannot keep the computer awake: " + root.errorText
            font: Roost.theme.metaFont
            color: Roost.theme.error
            wrapMode: Text.Wrap
            Accessible.role: Accessible.AlertMessage
        }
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
