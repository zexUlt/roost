import QtQuick
import QtQuick.Controls
import Roost.Api

// One node of the layout: a split, a stack of tabs or a panel slot, as its
// `kind` says. The nodes build each other, so a tree of any depth is shown.
Item {
    id: root

    required property var node
    required property var view
    // The child indices from the root to this node.
    required property var path

    // The node is the first leaf of the layout: it takes the keyboard at start.
    readonly property bool first: root.path.every(index => index === 0)
    // The node is on a page of a stack of tabs, or in a split or a stack that
    // is: the card is the stack's, and nothing under it has a card or a ring
    // of its own.
    property bool stacked: false

    // How narrow and how low the node may get; the split that holds it takes
    // them as the minimum of the child (design.md §6). A leaf: what
    // its panel declares (PanelSlot), 40 when it declares none. A split or a
    // stack of tabs: what its children need (SplitNode, TabNode).
    readonly property int defaultMinimum: 40
    readonly property real minWidth: root.node !== null && root.node.kind === "leaf" ? root.leafMinWidth : (structure.item?.minimumWidth ?? root.defaultMinimum)
    readonly property real minHeight: root.node !== null && root.node.kind === "leaf" ? root.leafMinHeight : (structure.item?.minimumHeight ?? root.defaultMinimum)
    // Written by the slot of the leaf (a Binding in the leaf component).
    property real leafMinWidth: root.defaultMinimum
    property real leafMinHeight: root.defaultMinimum

    // The room the shell area takes from the bottom of this node (a leaf or a
    // stack of tabs that touches the bottom of the layout; not the list that
    // keeps the whole height, not a page of a stack: its stack has the room).
    readonly property real bottomRoom: {
        if (root.stacked || root.node === null || root.node.kind === "split" || root.view.bottomReserve <= 0) {
            return 0;
        }
        if (root.node.kind === "leaf" && root.node.instance === root.view.leftListInstance) {
            return 0;
        }
        return root.view.touchesBottom(root.path) ? root.view.bottomReserve : 0;
    }

    // A split or a stack of tabs is loaded by file name: SplitNode and TabNode
    // use this type for their children, and a type that used them back would
    // be a cycle the QML engine refuses.
    Loader {
        id: structure

        anchors.fill: parent
        anchors.bottomMargin: root.bottomRoom
        source: {
            switch (root.node === null ? "" : root.node.kind) {
            case "split":
                return "SplitNode.qml";
            case "tabs":
                return "TabNode.qml";
            default:
                return "";
            }
        }
        onLoaded: {
            // The node last: it makes the children.
            item.view = Qt.binding(() => root.view);
            item.stacked = Qt.binding(() => root.stacked);
            item.path = Qt.binding(() => root.path);
            item.node = Qt.binding(() => root.node);
        }
    }

    Loader {
        anchors.fill: parent
        anchors.bottomMargin: root.bottomRoom
        sourceComponent: root.node !== null && root.node.kind === "leaf" ? leafComponent : null
    }

    // The width of the panel is stepped by the panel itself (`<`, `>`): by
    // `widthStep` pixels, and not past these bounds: the narrowest is the
    // minimum the panel declares.
    readonly property int widthStep: 20
    readonly property int widthMin: Math.ceil(root.minWidth)
    readonly property int widthMax: Math.max(560, root.widthMin)
    // The width the user stepped to, 0 if none. SplitNode takes it before the
    // size of the layout, and drops it when the layout gives a new size; it is
    // a property of its own, so that the binding of SplitNode to the layout
    // is not replaced by an assignment.
    property int stepped: 0

    // The split that holds this node resizes it by `step` steps along the
    // split, and the new size is reported once the split has laid out. A step
    // goes from the width the node has, and never against its direction: a
    // width saved over the bound gets narrower by a step, not cut to the
    // bound.
    function stepWidth(step) {
        const split = root.SplitView.view;
        if (split === null || split.orientation !== Qt.Horizontal) {
            return;
        }
        // The step before may not be laid out yet, a held key steps faster.
        const current = root.stepped > 0 ? root.stepped : Math.round(root.width);
        const target = current + step * root.widthStep;
        root.stepped = step > 0 ? Math.min(target, Math.max(current, root.widthMax)) : Math.max(target, Math.min(current, root.widthMin));
        Qt.callLater(() => split.reportSizes());
    }

    Component {
        id: leafComponent

        PanelCard {
            id: card

            objectName: "panelCard"
            bare: root.stacked
            focused: root.view.holdsLastFocused(root.node) && !root.view.bottomFocused

            PanelSlot {
                id: slot

                anchors.fill: parent
                objectName: "panelSlot"
                instanceId: root.node.instance
                panelType: root.node.panel
                chatAgents: root.view.chatAgents
                askedStore: root.view.terminalAsked
                resolveSource: instance => root.view.slotOf(instance)
                canClose: root.view.describe(root.node.instance).canClose
                hasInputs: root.view.describe(root.node.instance).hasInputs
                headerMenuOpen: root.view.headerMenuOpenFor(root.node.instance)
                onLinksRequested: root.view.edit("editLinks", {
                    keepKeyboard: root.view.keepKeyboardFor(slot)
                }, slot.instanceId)
                onSplitRequested: button => root.view.openSplitUnder(slot, button)
                onCloseRequested: root.view.edit("close", {
                    keepKeyboard: root.view.keepKeyboardFor(slot)
                }, slot.instanceId)
                onMenuButtonClicked: button => root.view.openMenuUnder(slot, button)

                Binding {
                    target: root
                    property: "leafMinWidth"
                    value: slot.minimumWidth
                }

                Binding {
                    target: root
                    property: "leafMinHeight"
                    value: slot.minimumHeight
                }

                // The keyboard is where the layout commands act, and the menu
                // takes it first: a right click chooses the panel.
                onActiveFocusChanged: {
                    if (slot.activeFocus) {
                        root.view.lastFocused = slot.instanceId;
                    }
                }
                onVisibleChanged: if (root.view.pendingFocus === slot.instanceId) {
                    Qt.callLater(root.view.applyPendingFocus);
                }
                onWidthChanged: if (root.view.pendingFocus === slot.instanceId) {
                    Qt.callLater(root.view.applyPendingFocus);
                }
                onMenuRequested: (x, y) => {
                    slot.forceActiveFocus();
                    root.view.openMenu(slot, x, y);
                }

                Component.onCompleted: {
                    root.view.slotCreated(slot);
                    root.view.registerSlot(slot);
                    // Late, and by the view: the layout may be replaced before it
                    // runs, and the slot and `root` with it.
                    if (root.first) {
                        root.view.takeKeyboardAtStart(slot.instanceId);
                    }
                }
                Component.onDestruction: root.view.unregisterSlot(slot)

                // The list panel's optional signals. `activated()`: the user chose
                // a row, so the keyboard goes to the panel the list feeds.
                // `widthStepRequested(step)`: `<` or `>`, a narrower (-1) or a
                // wider (+1) list, within bounds. `respawned(session)`: the agent
                // respawned a session of the list; a panel it feeds that shows it
                // and has the optional function `reopenWhenEnded(session)` opens
                // it again once the old attach has ended. A fed panel's optional
                // signals `removeRequested(session)` and `respawnRequested(session)`:
                // the list that feeds it, if it has the optional function
                // `askRemove(session)` or `askRespawn(session)`, asks in its dialog
                // whether to remove or respawn that session. A panel without them
                // is fine.
                Connections {
                    target: slot.panel
                    ignoreUnknownSignals: true

                    function onRemoveRequested(session) {
                        root.view.askFrom(slot.instanceId, "askRemove", session);
                    }

                    function onRespawnRequested(session) {
                        root.view.askFrom(slot.instanceId, "askRespawn", session);
                    }

                    function onActivated() {
                        root.view.focusFed(slot.instanceId);
                    }

                    // The chat of a session ("Answer in terminal") beside a terminal
                    // slot that shows that chat.
                    function onTerminalRequested() {
                        root.view.showTerminalOf(slot.instanceId);
                    }

                    function onRespawned(session) {
                        root.view.reopenFed(slot.instanceId, session);
                    }

                    function onWidthStepRequested(step) {
                        root.stepWidth(step);
                    }
                }
            }

            // The close of the panel menu, in the corner of the panel: the same
            // `edit("close")` (the last panel cannot be closed: the button is off).
            // Shown while the pointer is on the panel or the keyboard is in it, so
            // that it does not lie on a terminal that nobody touches. No focus.
            // A panel with a header (PanelHeader) has the close there instead.
            RoostIconButton {
                objectName: "panelClose"
                anchors.top: parent.top
                anchors.right: parent.right
                anchors.margins: Roost.theme.space
                visible: !slot.headerShown && (slot.hovered || slot.activeFocus)
                enabled: root.view.describe(slot.instanceId).canClose
                focusPolicy: Qt.NoFocus
                iconSize: 12
                tip: "Close panel"
                key: {
                    Roost.keymapRevision;
                    return Roost.keyOf("layout.close");
                }
                // Tabler Icons, icons/outline/x.svg (THIRD_PARTY_LICENSES).
                paths: '<path d="M18 6l-12 12"/><path d="M6 6l12 12"/>'
                // A panel that does not hold the keyboard is closed without
                // moving it: `keepKeyboard` is the panel of the keyboard that
                // the rebuilt layout gives it back to, "-" if the keyboard is
                // in no panel (the shell area, the top bar): it stays there.
                onClicked: root.view.edit("close", {
                    keepKeyboard: root.view.keepKeyboardFor(slot)
                }, slot.instanceId)
            }
        }
    }
}
