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
// The buttons of the layout (links, Split with…, the menu, the close) show
// while the pointer is on the slot, the keyboard is in it, or the menu that
// they opened is open, and take no keyboard; the links button of a panel that
// has inputs shows always: it is a state, not an action. The place for them is
// always taken, so that the title does not move. A header narrower than
// `fullWidth` has the menu and the close only: the others stay in the menu.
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
    readonly property int buttonStep: Roost.theme.iconButtonSize + Roost.theme.spaceSmall
    // The room of the buttons of the layout: links, Split with…, the menu and
    // the close; the narrow header has the last two.
    readonly property int fullButtonsWidth: 4 * Roost.theme.iconButtonSize + 3 * Roost.theme.spaceSmall
    readonly property int narrowButtonsWidth: 2 * Roost.theme.iconButtonSize + Roost.theme.spaceSmall
    readonly property real fixedWidth: root.leftPadding + root.titleMinimum + Roost.theme.panelGap + Roost.theme.space
    // The width at which the header has all four buttons and the title keeps
    // its minimum.
    readonly property real fullWidth: root.fixedWidth + root.fullButtonsWidth
    readonly property bool narrow: root.width < root.fullWidth
    readonly property int buttonsWidth: root.narrow ? root.narrowButtonsWidth : root.fullButtonsWidth
    readonly property real minimumWidth: root.fixedWidth + root.narrowButtonsWidth
    // The panel takes inputs (written by the layout node).
    readonly property bool hasInputs: root.slot.hasInputs
    readonly property bool broken: root.slot.brokenLinks !== ""
    // A link is set, working or not: `link-off` is for none.
    readonly property bool linked: root.slot.links.length > 0 || root.broken
    readonly property string linksTip: {
        const lines = root.slot.links.map(link => link.input + " ← " + link.from + "." + link.output);
        if (root.broken) {
            lines.push("Link does not work: " + root.slot.brokenLinks);
        }
        return (root.hasInputs ? (lines.length > 0 ? lines.join("\n") : "Not linked") + "\nEdit links…" : "No inputs to link");
    }
    // The top of the title: the same with a subtitle and without, so that the
    // titles of neighbours stand on one baseline.
    readonly property real titleTop: Math.max(Roost.theme.space, Math.round((76 - titleLabel.implicitHeight) / 2))

    // 76 is the height of the head of the lists strip (18-style.md): the
    // headers of neighbours stand on one line.
    implicitHeight: Math.max(76, root.titleTop + column.implicitHeight + Roost.theme.space)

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
            Layout.alignment: Qt.AlignTop
            Layout.topMargin: root.titleTop
            spacing: 2

            Label {
                id: titleLabel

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
            Layout.alignment: Qt.AlignTop
            // The middle of the buttons is the middle of the title line.
            Layout.topMargin: root.titleTop + Math.round((titleLabel.implicitHeight - Roost.theme.iconButtonSize) / 2)

            // At fixed places, so that a button that is shown is where it will
            // be (a Row lays out late).
            Item {
                anchors.fill: parent

                // Opens the editor of the links of this panel, as the item
                // Edit links… of the menu. `link` when the panel is fed,
                // `link-off` when it has inputs and no link set, `link` in the warning
                // colour when a link is set and does not work: the shape says it.
                RoostIconButton {
                    objectName: "panelLinks"
                    x: 0
                    visible: !root.narrow && (root.hasInputs || root.active)
                    enabled: root.hasInputs
                    focusPolicy: Qt.NoFocus
                    tip: root.linksTip
                    tint: root.broken ? Roost.theme.warning : null
                    key: {
                        Roost.keymapRevision;
                        return root.hasInputs ? Roost.keyOf("layout.editLinks") : "";
                    }
                    // Tabler Icons, icons/outline/link.svg and link-off.svg (THIRD_PARTY_LICENSES).
                    paths: root.linked ? '<path d="M9 15l6 -6"/><path d="M11 6l.463 -.536a5 5 0 0 1 7.071 7.072l-.534 .464"/><path d="M13 18l-.397 .534a5.068 5.068 0 0 1 -7.127 0a4.972 4.972 0 0 1 0 -7.071l.524 -.463"/>' : '<path d="M9 15l3 -3m2 -2l1 -1"/><path d="M11 6l.463 -.536a5 5 0 0 1 7.071 7.072l-.534 .464"/><path d="M3 3l18 18"/><path d="M13 18l-.397 .534a5.068 5.068 0 0 1 -7.127 0a4.972 4.972 0 0 1 0 -7.071l.524 -.463"/>'
                    onClicked: root.slot.linksRequested()
                }

                // The menu of the panel types, under the button.
                RoostIconButton {
                    objectName: "panelSplit"
                    x: root.buttonStep
                    visible: !root.narrow && root.active
                    focusPolicy: Qt.NoFocus
                    tip: "Split with…"
                    // Tabler Icons, icons/outline/layout-columns.svg (THIRD_PARTY_LICENSES).
                    paths: '<path d="M4 6a2 2 0 0 1 2 -2h12a2 2 0 0 1 2 2v12a2 2 0 0 1 -2 2h-12a2 2 0 0 1 -2 -2l0 -12"/><path d="M12 4l0 16"/>'
                    onClicked: root.slot.splitRequested(this)
                }

                RoostIconButton {
                    objectName: "panelMenuButton"
                    x: root.narrow ? 0 : 2 * root.buttonStep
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
                    x: root.narrow ? root.buttonStep : 3 * root.buttonStep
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
