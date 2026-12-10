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

        Switch {
            id: enabledSwitch

            objectName: "enabledSwitch"
            implicitHeight: 38
            font: Roost.theme.uiFont
            spacing: 12
            text: "Keep the computer awake while a session works"
            onToggled: Roost.store.patch(root.pluginId, {
                "settings": {
                    "enabled": checked
                }
            }, error => root.read())

            // The track and the knob in the tokens: `primary` on, `textMuted`
            // off (the knob keeps its contrast).
            indicator: Rectangle {
                x: enabledSwitch.leftPadding
                y: (enabledSwitch.height - height) / 2
                implicitWidth: 40
                implicitHeight: 22
                radius: height / 2
                color: enabledSwitch.checked ? Roost.theme.primary : Roost.theme.textMuted

                // The ring of the focus around the track, outside with a gap
                // of 2 px.
                Rectangle {
                    anchors.fill: parent
                    anchors.margins: -(2 + Roost.theme.cursorRingWidth)
                    visible: enabledSwitch.visualFocus
                    radius: height / 2
                    color: "transparent"
                    border.width: Roost.theme.cursorRingWidth
                    border.color: Roost.theme.focus
                }

                Rectangle {
                    x: enabledSwitch.checked ? parent.width - width - 2 : 2
                    y: 2
                    width: parent.height - 4
                    height: width
                    radius: width / 2
                    color: Roost.theme.surface
                }
            }
            contentItem: Text {
                text: enabledSwitch.text
                font: enabledSwitch.font
                color: Roost.theme.text
                verticalAlignment: Text.AlignVCenter
                leftPadding: enabledSwitch.indicator.width + enabledSwitch.spacing
            }
            background: null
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
