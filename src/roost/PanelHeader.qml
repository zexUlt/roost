import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Roost.Api

// The header of a panel (design.md §6, "Шапка панели"): the title of the panel
// that the slot shows, a second line under it, and the buttons of the layout,
// the panel menu and the close. It is drawn on the card of the slot, with no
// fill and no line, and read from the shown panel's optional properties
// (`panelTitle`, `panelSubtitle`); the slot shows it only for a panel that has
// a `panelTitle`.
//
// The buttons of the layout show while the pointer is on the slot, the keyboard
// is in it, or the menu that they opened is open, and take no keyboard. The
// place for them is always taken, so that the title does not move.
Item {
    id: root

    // The slot (PanelSlot) that holds the header.
    required property var slot

    readonly property Item panel: root.slot.shownPanel
    readonly property string title: root.read("panelTitle")
    readonly property string subtitle: root.read("panelSubtitle")
    readonly property bool active: root.slot.hovered || root.slot.activeFocus || root.slot.headerMenuOpen

    readonly property int leftPadding: 20
    readonly property int titleMinimum: 80
    // The room of the buttons of the layout: the menu and the close.
    readonly property int buttonsWidth: 2 * Roost.theme.iconButtonSize + Roost.theme.spaceSmall
    readonly property real minimumWidth: root.leftPadding + root.titleMinimum + Roost.theme.panelGap + root.buttonsWidth + Roost.theme.space

    // 76 is the height of the head of the lists strip (18-style.md): the
    // headers of neighbours stand on one line.
    implicitHeight: Math.max(76, column.implicitHeight + 2 * Roost.theme.panelPadding)

    function read(name) {
        const value = root.panel !== null ? root.panel[name] : undefined;
        // One line, as the sessions list shows a title (SessionsPanel.oneLine).
        return typeof value === "string" ? value.replace(/[\u0000-\u001f\u007f-\u009f\u2028\u2029]/g, " ") : "";
    }

    RowLayout {
        anchors.fill: parent
        anchors.leftMargin: root.leftPadding
        anchors.rightMargin: Roost.theme.space
        spacing: 0

        ColumnLayout {
            id: column

            Layout.fillWidth: true
            Layout.minimumWidth: root.titleMinimum
            Layout.alignment: Qt.AlignVCenter
            spacing: 2

            Label {
                objectName: "panelHeaderTitle"
                Layout.fillWidth: true
                elide: Text.ElideRight
                font: Roost.theme.headingFont
                color: Roost.theme.textStrong
                textFormat: Text.PlainText
                text: root.title
                Accessible.role: Accessible.Heading
            }

            Label {
                objectName: "panelHeaderSubtitle"
                Layout.fillWidth: true
                visible: text !== ""
                elide: Text.ElideMiddle
                font: Roost.theme.metaFont
                color: Roost.theme.textSecondary
                textFormat: Text.PlainText
                text: root.subtitle
            }
        }

        Item {
            Layout.preferredWidth: Roost.theme.panelGap
        }

        Item {
            Layout.preferredWidth: root.buttonsWidth
            Layout.preferredHeight: Roost.theme.iconButtonSize
            Layout.alignment: Qt.AlignVCenter

            // At fixed places, so that a button that is shown is where it will
            // be (a Row lays out late).
            Item {
                anchors.fill: parent

                RoostIconButton {
                    objectName: "panelMenuButton"
                    x: 0
                    visible: root.active
                    focusPolicy: Qt.NoFocus
                    tip: "Panel menu"
                    // Tabler Icons, icons/outline/dots.svg (THIRD_PARTY_LICENSES).
                    paths: '<path d="M4 12a1 1 0 1 0 2 0a1 1 0 1 0 -2 0"/><path d="M11 12a1 1 0 1 0 2 0a1 1 0 1 0 -2 0"/><path d="M18 12a1 1 0 1 0 2 0a1 1 0 1 0 -2 0"/>'
                    onClicked: root.slot.menuButtonClicked(this)
                }

                // The same `edit("close")` as the item Close of the menu (the last
                // panel cannot be closed: the button is off).
                RoostIconButton {
                    objectName: "panelClose"
                    x: Roost.theme.iconButtonSize + Roost.theme.spaceSmall
                    visible: root.active
                    enabled: root.slot.canClose
                    focusPolicy: Qt.NoFocus
                    tip: "Close panel"
                    key: {
                        Roost.keymapRevision;
                        return Roost.keyOf("layout.close");
                    }
                    // Tabler Icons, icons/outline/x.svg (THIRD_PARTY_LICENSES).
                    paths: '<path d="M18 6l-12 12"/><path d="M6 6l12 12"/>'
                    onClicked: root.slot.closeRequested()
                }
            }
        }
    }
}
