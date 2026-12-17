import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Roost.Api

// The header of a panel (design.md §6, "Шапка панели"): the title of the panel
// that the slot shows, a second line under it, the controls the panel hands
// over, and the buttons of the layout, the panel menu and the close. It is
// drawn on the card of the slot, with no fill and no line, and read from the
// shown panel's optional properties (`panelTitle`, `panelSubtitle`,
// `panelLeading`, `panelControls`); the slot shows it only for a panel that has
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
    // The controls the panel hands over: before the title, and before the
    // buttons of the layout.
    readonly property Item leading: root.panelItem("panelLeading")
    readonly property Item controls: root.panelItem("panelControls")

    readonly property bool active: root.slot.hovered || root.slot.activeFocus || root.slot.headerMenuOpen

    readonly property int leftPadding: root.leading !== null ? Roost.theme.panelPadding : 20
    readonly property int titleMinimum: 80
    // The room of the buttons of the layout: the menu and the close.
    readonly property int buttonsWidth: 2 * Roost.theme.iconButtonSize + Roost.theme.spaceSmall
    readonly property real minimumWidth: root.leftPadding + (root.leading !== null ? leadingBox.width + 6 : 0) + root.titleMinimum + (root.controls !== null ? controlsBox.width + Roost.theme.space : 0) + Roost.theme.panelGap + root.buttonsWidth + Roost.theme.space

    // 76 is the height of the head of the lists strip (18-style.md): the
    // headers of neighbours stand on one line.
    implicitHeight: Math.max(76, column.implicitHeight + 2 * Roost.theme.panelPadding)

    property var placed: ({
            "leading": null,
            "controls": null
        })

    function read(name) {
        const value = root.panel !== null ? root.panel[name] : undefined;
        return typeof value === "string" ? value : "";
    }

    function panelItem(name) {
        const value = root.panel !== null ? root.panel[name] : undefined;
        return value instanceof Item ? value : null;
    }

    // The controls of the shown panel are in the header, those of the panel
    // that is not shown are not: the item stays the panel's, only its parent
    // moves.
    function arrange() {
        const want = {
            "leading": root.leading,
            "controls": root.controls
        };
        const boxes = {
            "leading": leadingBox,
            "controls": controlsBox
        };
        for (const key of ["leading", "controls"]) {
            const old = root.placed[key];
            if (old !== null && old !== want[key]) {
                old.parent = null;
            }
            if (want[key] !== null) {
                want[key].parent = boxes[key];
            }
            root.placed[key] = want[key];
        }
    }

    onLeadingChanged: root.arrange()
    onControlsChanged: root.arrange()

    RowLayout {
        anchors.fill: parent
        anchors.leftMargin: root.leftPadding
        anchors.rightMargin: Roost.theme.space
        spacing: 0

        Item {
            id: leadingBox

            Layout.preferredWidth: childrenRect.width
            Layout.preferredHeight: childrenRect.height
            Layout.rightMargin: 6
            visible: root.leading !== null
        }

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
            id: controlsBox

            Layout.preferredWidth: childrenRect.width
            Layout.preferredHeight: childrenRect.height
            Layout.leftMargin: Roost.theme.space
            visible: root.controls !== null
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
