import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Roost.Api

// The header of a panel (design.md §6, "Шапка панели"): the title of the panel
// that the slot shows, a second line under it, and the buttons of the layout,
// the panel menu and the close. It is drawn on the card of the slot, with no
// fill and no line, and read from the shown panel's optional properties
// (`panelTitle`, `panelSubtitle`); the slot shows it for every panel, with
// the instance id for a title when the panel has no `panelTitle`. The panel may also give `panelControls`, an Item (with an implicit
// size) with its own controls: the header takes it as a visual child between the title and
// the buttons of the layout, and lets it go when another panel is shown. The
// QObject parent stays the panel, so `findChild` and `id` work as before. The
// header writes the width left for the controls into `panelControlsRoom` of the
// panel, if it declares that.
//
// The buttons of the layout (the other view, links, Split with…, the menu, the
// close) show always, save while roostd is waited for, and take no keyboard.
// The first is there for a slot with a second view (chat and terminal) only. A
// header narrower than `fullWidth` has no links and Split with…: they stay in
// the menu.
Item {
    id: root

    // The slot (PanelSlot) that holds the header.
    required property var slot

    readonly property Item panel: root.slot.shownPanel
    // roostd has not answered yet: the header keeps its place (the layout does
    // not jump in height when the panels come) but has no title and no buttons.
    readonly property bool waiting: root.slot.waiting
    // The title of the panel, or the id of the slot when the panel has none or
    // an empty one (and for the placeholder of a panel that is not there).
    readonly property string title: root.waiting ? "" : (root.read("panelTitle") || root.slot.instanceId)
    readonly property string subtitle: root.read("panelSubtitle")

    // The control before the title (`panelLeading`), or null. It stands on
    // `panelPadding`; the title starts `spaceSmall` after the square it sits
    // in (its hover background stays off the title), else 20 from the edge.
    readonly property Item leading: {
        const item = root.panel !== null ? root.panel["panelLeading"] : null;
        return item instanceof Item ? item : null;
    }
    readonly property int leftPadding: root.leading !== null ? Math.round(Roost.theme.panelPadding + root.leading.implicitWidth + Roost.theme.spaceSmall) : 20
    // The least room of the title: 80, or what the panel asks for with
    // `panelTitleMinimum` (a number) so that its own titles stay whole.
    readonly property int titleMinimum: {
        const wanted = root.panel !== null ? root.panel["panelTitleMinimum"] : undefined;
        return typeof wanted === "number" && Number.isFinite(wanted) ? Math.max(80, Math.ceil(wanted)) : 80;
    }
    readonly property int buttonStep: Roost.theme.iconButtonSize + Roost.theme.spaceSmall
    // The room of the buttons of the layout: the other view, links, Split with…,
    // the menu and the close; the narrow header has no links and Split with…. A
    // panel with no inputs has no place for the links button, and a panel with
    // no second view none for the first, so that its own controls stand right
    // before the others.
    readonly property int switchStep: root.slot.hasOtherView ? root.buttonStep : 0
    readonly property int linksStep: root.hasInputs ? root.buttonStep : 0
    readonly property int fullButtonsWidth: 3 * Roost.theme.iconButtonSize + 2 * Roost.theme.spaceSmall + root.switchStep + root.linksStep
    readonly property int narrowButtonsWidth: 2 * Roost.theme.iconButtonSize + Roost.theme.spaceSmall + root.switchStep
    readonly property real fixedWidth: root.leftPadding + root.titleMinimum + Roost.theme.panelGap + Roost.theme.space
    // The controls of the shown panel (`panelControls`), or null, and the room
    // they take: their width and the space before them, 0 when they show nothing.
    readonly property Item controls: {
        const item = root.panel !== null ? root.panel["panelControls"] : null;
        return item instanceof Item ? item : null;
    }
    // The size of the controls is their implicit size (an Item that holds them
    // sizes itself by it; the header gives it that size).
    readonly property real controlsWidth: root.controls !== null ? root.controls.implicitWidth : 0
    readonly property real controlsHeight: root.controls !== null ? root.controls.implicitHeight : 0
    readonly property real holderHeight: Math.max(Roost.theme.iconButtonSize, root.controlsHeight)
    readonly property real controlsSpan: root.controlsWidth > 0 ? Roost.theme.space + root.controlsWidth : 0
    // The width at which the header has all its buttons and the title keeps
    // its minimum, with the controls of the panel.
    readonly property real fullWidth: root.fixedWidth + root.controlsSpan + root.fullButtonsWidth
    readonly property bool narrow: root.width < root.fullWidth
    readonly property int buttonsWidth: root.narrow ? root.narrowButtonsWidth : root.fullButtonsWidth
    readonly property real minimumWidth: root.fixedWidth + root.controlsSpan + root.narrowButtonsWidth
    // What the controls may take when all the buttons are there: it does not
    // depend on `narrow`, which depends on the controls.
    readonly property real controlsRoom: Math.max(0, root.width - root.fixedWidth - Roost.theme.space - root.fullButtonsWidth)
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
        return (lines.length > 0 ? lines.join("\n") : "Not linked") + "\nEdit links…";
    }
    // The top of the title: the same with a subtitle and without, so that the
    // titles of neighbours stand on one baseline.
    readonly property real titleTop: Math.max(Roost.theme.space, Math.round((76 - titleLabel.implicitHeight) / 2))

    // 76 is the height of the head of the lists strip (18-style.md): the
    // headers of neighbours stand on one line.
    implicitHeight: Math.max(76, root.titleTop + column.implicitHeight + Roost.theme.space)

    // The controls of the panel are visual children of the holder while the
    // panel is shown; the previous ones are let go, unless another header took
    // them (a slot that a new one has displaced).
    property Item adopted: null
    property Item adoptedLeading: null

    function adopt() {
        if (root.adoptedLeading !== null && root.adoptedLeading !== root.leading && root.adoptedLeading.parent === leadingHolder) {
            root.adoptedLeading.parent = null;
        }
        root.adoptedLeading = root.leading;
        if (root.leading !== null) {
            root.leading.parent = leadingHolder;
        }
        if (root.adopted !== null && root.adopted !== root.controls && root.adopted.parent === holder) {
            root.adopted.parent = null;
        }
        root.adopted = root.controls;
        if (root.controls !== null) {
            root.controls.parent = holder;
            root.controls.x = 0;
        }
    }

    function writeRoom() {
        if (root.panel !== null && root.panel["panelControlsRoom"] !== undefined) {
            root.panel["panelControlsRoom"] = root.controlsRoom;
        }
    }

    onControlsChanged: adopt()
    onLeadingChanged: adopt()
    onControlsRoomChanged: writeRoom()
    onPanelChanged: writeRoom()
    Component.onCompleted: {
        adopt();
        writeRoom();
    }

    function read(name) {
        const value = root.panel !== null ? root.panel[name] : undefined;
        // One line, as the sessions list shows a title (SessionsPanel.oneLine).
        return typeof value === "string" ? value.replace(/[\u0000-\u001f\u007f-\u009f\u2028\u2029]/g, " ") : "";
    }

    // The leading control of the panel, on the title line.
    Item {
        id: leadingHolder

        x: Roost.theme.panelPadding
        y: root.titleTop + Math.round((titleLabel.implicitHeight - height) / 2)
        width: root.leading !== null ? root.leading.implicitWidth : 0
        height: root.leading !== null ? root.leading.implicitHeight : 0

        Binding {
            target: root.leading
            property: "width"
            value: leadingHolder.width
            when: root.leading !== null
        }

        Binding {
            target: root.leading
            property: "height"
            value: leadingHolder.height
            when: root.leading !== null
        }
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
            Layout.preferredWidth: root.controlsWidth > 0 ? Roost.theme.space : 0
        }

        // The controls of the panel, in the middle of the title line.
        Item {
            id: holder

            Layout.preferredWidth: root.controlsWidth
            Layout.preferredHeight: root.holderHeight
            Layout.alignment: Qt.AlignTop
            Layout.topMargin: root.titleTop + Math.round((titleLabel.implicitHeight - root.holderHeight) / 2)

            // The controls have their implicit size: an item of no size takes no
            // click for its children.
            Binding {
                target: root.controls
                property: "width"
                value: root.controlsWidth
                when: root.controls !== null
            }

            Binding {
                target: root.controls
                property: "height"
                value: root.controlsHeight
                when: root.controls !== null
            }

            Binding {
                target: root.controls
                property: "y"
                value: Math.round((root.holderHeight - root.controlsHeight) / 2)
                when: root.controls !== null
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

                // The command chat.toggleView for this panel. The picture and
                // the name say what it switches to; off, the reason is the
                // description and the tip of the item over it.
                RoostIconButton {
                    id: switchView

                    readonly property bool toTerminal: root.slot.shownType === "chat.view"

                    objectName: "panelSwitchView"
                    x: 0
                    visible: root.slot.hasOtherView && !root.waiting
                    enabled: root.slot.switchRefusal === ""
                    focusPolicy: Qt.NoFocus
                    tip: toTerminal ? "Switch to Terminal" : "Switch to Chat"
                    Accessible.description: root.slot.switchRefusal
                    key: {
                        Roost.keymapRevision;
                        return Roost.keyOf("chat.toggleView");
                    }
                    // Tabler Icons, icons/outline/terminal-2.svg and message.svg (THIRD_PARTY_LICENSES).
                    paths: toTerminal ? '<path d="M8 9l3 3l-3 3"/><path d="M13 15l3 0"/><path d="M3 6a2 2 0 0 1 2 -2h14a2 2 0 0 1 2 2v12a2 2 0 0 1 -2 2h-14a2 2 0 0 1 -2 -2l0 -12"/>' : '<path d="M8 9h8"/><path d="M8 13h6"/><path d="M18 4a3 3 0 0 1 3 3v8a3 3 0 0 1 -3 3h-5l-5 3v-3h-2a3 3 0 0 1 -3 -3v-8a3 3 0 0 1 3 -3h12"/>'
                    onClicked: root.slot.toggleView()
                }

                // A button that is off gets no hover: its tip is here.
                Item {
                    objectName: "panelSwitchViewOff"
                    anchors.fill: switchView
                    visible: switchView.visible && !switchView.enabled
                    ToolTip.visible: switchViewHover.hovered
                    ToolTip.delay: 600
                    ToolTip.text: switchView.tip + "\nNot now: " + root.slot.switchRefusal

                    HoverHandler {
                        id: switchViewHover
                    }
                }

                // Opens the editor of the links of this panel, as the item
                // Edit links… of the menu. `link` when the panel is fed,
                // `link-off` when it has inputs and no link set, `link` in the warning
                // colour when a link is set and does not work: the shape says it.
                RoostIconButton {
                    objectName: "panelLinks"
                    x: root.switchStep
                    visible: !root.narrow && root.hasInputs && !root.waiting
                    focusPolicy: Qt.NoFocus
                    tip: root.linksTip
                    tint: root.broken ? Roost.theme.warning : null
                    key: {
                        Roost.keymapRevision;
                        return Roost.keyOf("layout.editLinks");
                    }
                    // Tabler Icons, icons/outline/link.svg and link-off.svg (THIRD_PARTY_LICENSES).
                    paths: root.linked ? '<path d="M9 15l6 -6"/><path d="M11 6l.463 -.536a5 5 0 0 1 7.071 7.072l-.534 .464"/><path d="M13 18l-.397 .534a5.068 5.068 0 0 1 -7.127 0a4.972 4.972 0 0 1 0 -7.071l.524 -.463"/>' : '<path d="M9 15l3 -3m2 -2l1 -1"/><path d="M11 6l.463 -.536a5 5 0 0 1 7.071 7.072l-.534 .464"/><path d="M3 3l18 18"/><path d="M13 18l-.397 .534a5.068 5.068 0 0 1 -7.127 0a4.972 4.972 0 0 1 0 -7.071l.524 -.463"/>'
                    onClicked: root.slot.linksRequested()
                }

                // The menu of the panel types, under the button.
                RoostIconButton {
                    objectName: "panelSplit"
                    x: root.switchStep + root.linksStep
                    visible: !root.narrow && !root.waiting
                    focusPolicy: Qt.NoFocus
                    tip: "Split with…"
                    // Tabler Icons, icons/outline/layout-columns.svg (THIRD_PARTY_LICENSES).
                    paths: '<path d="M4 6a2 2 0 0 1 2 -2h12a2 2 0 0 1 2 2v12a2 2 0 0 1 -2 2h-12a2 2 0 0 1 -2 -2l0 -12"/><path d="M12 4l0 16"/>'
                    onClicked: root.slot.splitRequested(this)
                }

                RoostIconButton {
                    objectName: "panelMenuButton"
                    x: root.switchStep + (root.narrow ? 0 : root.linksStep + root.buttonStep)
                    visible: !root.waiting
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
                    x: root.switchStep + (root.narrow ? root.buttonStep : root.linksStep + 2 * root.buttonStep)
                    visible: !root.waiting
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
