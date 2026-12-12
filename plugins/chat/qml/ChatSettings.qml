import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Roost.Api

// The settings page of the chat plugin (contributes.settings, design.md §5):
// one switch, off by default, that picks what a session opens in, the agent's
// own TUI or the panel chat.view. The window reads the value and swaps the
// view of the terminal slot of the default layout (roost/shell.cpp).
//
// The page reads and writes the document of its plugin: `settings.openInChat`
// is the user's, written here with one store.patch. The page follows
// store.changed.
Item {
    id: root

    // Set by the window before Component.onCompleted.
    property string pluginId

    implicitHeight: column.implicitHeight

    function showDocument(document) {
        const settings = document && typeof document.settings === "object" && document.settings !== null ? document.settings : {};
        openSwitch.checked = settings.openInChat === true;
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
            id: openSwitch

            objectName: "openInChatSwitch"
            implicitHeight: 38
            font: Roost.theme.uiFont
            spacing: 12
            text: "Open sessions in the chat"
            onToggled: Roost.store.patch(root.pluginId, {
                "settings": {
                    "openInChat": checked
                }
            }, error => root.read())

            // The track and the knob in the tokens: `primary` on, `textMuted`
            // off (the knob keeps its contrast).
            indicator: Rectangle {
                x: openSwitch.leftPadding
                y: (openSwitch.height - height) / 2
                implicitWidth: 40
                implicitHeight: 22
                radius: height / 2
                color: openSwitch.checked ? Roost.theme.primary : Roost.theme.textMuted

                // The ring of the focus around the track, outside with a gap
                // of 2 px.
                Rectangle {
                    anchors.fill: parent
                    anchors.margins: -(2 + Roost.theme.cursorRingWidth)
                    visible: openSwitch.visualFocus
                    radius: height / 2
                    color: "transparent"
                    border.width: Roost.theme.cursorRingWidth
                    border.color: Roost.theme.focus
                }

                Rectangle {
                    x: openSwitch.checked ? parent.width - width - 2 : 2
                    y: 2
                    width: parent.height - 4
                    height: width
                    radius: width / 2
                    color: Roost.theme.surface
                }
            }
            contentItem: Text {
                text: openSwitch.text
                font: openSwitch.font
                color: Roost.theme.text
                verticalAlignment: Text.AlignVCenter
                leftPadding: openSwitch.indicator.width + openSwitch.spacing
            }
            background: null
        }

        Label {
            Layout.fillWidth: true
            text: "Off: every session opens in the terminal of its agent. On: a session of an agent with a chat opens in the chat panel instead; \"Answer in terminal\" there shows the terminal until you choose another session. Terminals you added with \"Split with…\" and sessions of other agents stay as they are."
            font: Roost.theme.metaFont
            color: Roost.theme.textSecondary
            wrapMode: Text.Wrap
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
