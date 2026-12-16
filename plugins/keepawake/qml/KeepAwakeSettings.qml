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
    Layout.minimumWidth: sleepGroup.leastWidth

    function showDocument(document) {
        const settings = document && typeof document.settings === "object" && document.settings !== null ? document.settings : {};
        enabledSwitch.checked = settings.enabled === true;
        const state = document && typeof document.state === "object" && document.state !== null ? document.state : {};
        errorText = typeof state.error === "string" ? state.error : "";
    }

    function writeEnabled(value) {
        Roost.store.patch(pluginId, {
            "settings": {
                "enabled": value
            }
        }, error => read());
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
        spacing: Roost.theme.space

        SettingsGroup {
            id: sleepGroup

            title: "Sleep"

            SettingsRow {
                id: enabledRow

                title: "Keep the computer awake while a session works"
                help: "The screen may still turn off. The computer sleeps as usual when no session works."
                // Off is the default.
                modified: enabledSwitch.checked
                returnTo: enabledSwitch
                resetName: "enabledReset"
                onReset: {
                    enabledSwitch.checked = false;
                    root.writeEnabled(false);
                }
                footer: Label {
                    objectName: "keepAwakeError"
                    Layout.fillWidth: true
                    visible: root.errorText !== ""
                    text: "Cannot keep the computer awake: " + root.errorText
                    font: Roost.theme.metaFont
                    color: Roost.theme.error
                    wrapMode: Text.Wrap
                    Accessible.role: Accessible.AlertMessage
                }

                RoostSwitch {
                    id: enabledSwitch

                    objectName: "enabledSwitch"
                    Accessible.name: enabledRow.title
                    onToggled: root.writeEnabled(checked)
                }
            }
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
