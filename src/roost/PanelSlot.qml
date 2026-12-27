import QtQuick
import QtQuick.Controls
import QtQml.Models
import Roost.Api

// A place of the window's layout that shows one panel of a plugin. The shell
// (roost::Shell) writes `panel`, `error`, `links`, `linkInput` and
// `linkOutput`; this item only shows the panel, or says why there is none, and
// keeps the links of the panel as bindings. The panel is owned by
// the loader and never deleted from here.
//
// A slot of terminal.view or chat.view has a second view of its session,
// `otherPanel` (design.md §6): the chat.view of a terminal, the terminal.view
// of a chat. The shell makes it only while it is needed: the person chose it
// (chat.toggleView, "Answer in terminal": `viewFor`), or, for the terminal of
// the default layout, the setting is on (`chatByDefault`). The slot shows one
// of the two at a time; the other is hidden and gets no session from the
// links, so a terminal that is not shown holds no channel.
FocusScope {
    id: root

    // The type of panel this slot asks for, e.g. "sessions.list".
    property string panelType
    // The id of the panel in the window's layout; empty for a slot of a window
    // that has no layout.
    property string instanceId
    // The live panel, or null.
    property Item panel: null
    // The second view of the same place, or null: see above. `panel` stays the
    // one that the slot is made for; the links of the slot feed `otherPanel`
    // too.
    property Item otherPanel: null
    // The slot is a chat: its own view is the chat, the other is the terminal.
    readonly property bool chatLeaf: root.panelType === "chat.view"
    readonly property string otherType: root.chatLeaf ? "terminal.view" : "chat.view"
    // The ids of the agents that have a chat; given by the layout view.
    property var chatAgents: []
    // Why there is no panel; empty when there is one.
    property string error
    // The slot waits for roostd (`error` says so): the header has no title and
    // no buttons. The text is the one Shell::ErrorFor writes.
    readonly property bool waiting: root.panel === null && root.error === "waiting for roostd"
    // The property of the panel that a link writes to, and the one it reads
    // from; empty when the panel has none, so the link is off.
    property string linkInput
    property string linkOutput
    // The links that feed the inputs of this panel and work: [{input, from,
    // output}], `from` the instance id of the slot of the source panel.
    property var links: []
    // Why a link that is set does not work, one line; empty when every link
    // works or none is set.
    property string brokenLinks: ""
    // The slot of an instance id, or null; given by the layout view.
    property var resolveSource: instance => null
    // Whether a terminal.view leaf shows the terminal of a session; given by
    // the layout view.
    property var terminalLeafShows: session => false

    // How narrow and how low the panel may get: its optional properties
    // `minimumWidth` and `minimumHeight`, 40 when it declares none, a value
    // that is not a finite number, or one under 40: no panel goes below 40.
    // The split of the layout keeps the slot at least this big; the size in
    // the document changes only when a drag of a divider writes the shown sizes.
    // The header (PanelHeader) is over the panel: its width and height count.
    readonly property real minimumWidth: Math.max(root.declared("minimumWidth"), header.minimumWidth)
    readonly property real minimumHeight: root.declared("minimumHeight") + header.height

    // The pointer is on the slot (passive: a terminal keeps its mouse).
    readonly property bool hovered: hover.hovered
    // Written by the layout node: the panel may be closed, and it takes inputs.
    property bool canClose: false
    property bool hasInputs: false
    // The buttons of the header ask the layout node.
    signal closeRequested
    signal linksRequested
    signal splitRequested(Item button)
    signal menuButtonClicked(Item button)

    // The session that the links bring: the output of the source of the first
    // link that has a panel, or null.
    readonly property var linkedSession: {
        for (const link of root.links) {
            const source = root.resolveSource(link.from);
            if (source && source.panel) {
                return source.panel[link.output] ?? null;
            }
        }
        return null;
    }
    // The view that the person chose for a session, {agent, id, view}, `view`
    // "terminal" or "chat", or null: "Answer in terminal" of the chat and the
    // command chat.toggleView write it. It holds while the links bring that
    // session, and goes with the first other (the setting `openInChat` is the
    // view again): the state of the window, not stored.
    // The layout view keeps it by instance id (`askedStore`), so a new slot
    // of the same instance (the layout is published again) takes it over.
    property var askedStore: ({})
    property var viewFor: root.askedStore[root.instanceId] ?? null
    onViewForChanged: {
        if (root.viewFor === null) {
            delete root.askedStore[root.instanceId];
        } else {
            root.askedStore[root.instanceId] = root.viewFor;
        }
    }
    // A chat slot gives the terminal of its session up to a terminal.view leaf
    // that shows it: it is the chat again, the choice gone. Only chat slots
    // give way, and to terminal slots alone, so none can take it back in turn.
    readonly property bool yields: root.chatLeaf && root.otherWanted && root.terminalLeafShows(root.linkedSession)
    // Later: the choice is what `yields` reads.
    onYieldsChanged: Qt.callLater(root.giveWay)
    function giveWay() {
        if (root.yields) {
            root.viewFor = null;
        }
    }
    // Written by the shell: the setting `openInChat` for the terminal of the
    // default layout, the view of a session that the person has not chosen a
    // view for; false for every other slot.
    property bool chatByDefault: false
    // Written by the shell: it could not make `otherPanel`, so `panel` shows
    // the session whatever the view.
    property bool otherUnavailable: false
    // The person chose the other view: the shell makes `otherPanel` even while
    // the setting is off, and lets it go when this turns false.
    readonly property bool otherWanted: root.viewFor !== null && root.viewFor.view === (root.chatLeaf ? "terminal" : "chat")
    // Whether the chat is what the session `s` shows. A chat slot: unless the
    // person chose the terminal. A terminal slot: its agent has a chat and the
    // person chose it, or chose nothing and the setting is on. The choice, not
    // the panel: the panel of the session before outlives the switch.
    function inChat(s) {
        if (s === null) {
            return false;
        }
        const choice = root.sameSession(root.viewFor, s) ? root.viewFor.view : "";
        if (root.chatLeaf) {
            return choice !== "terminal" || root.otherUnavailable;
        }
        if (root.otherUnavailable || !root.chatAgents.includes(s.agent)) {
            return false;
        }
        return choice === "chat" || (choice !== "terminal" && root.chatByDefault);
    }
    // Whether the slot shows `otherPanel`.
    readonly property bool otherShown: root.otherPanel !== null && root.linkedSession !== null && root.inChat(root.linkedSession) !== root.chatLeaf
    // The type of the panel that is shown: what the keys with `when` and the
    // menu read, so that a key of the terminal does not act in the chat.
    readonly property string shownType: root.otherShown ? root.otherType : root.panelType
    // The panel that is shown, or null.
    readonly property Item shownPanel: root.otherShown ? root.otherPanel : root.panel

    // The session for the chat (`chat` true) or the terminal of this slot:
    // only one of the two gets it.
    function forView(chat, s) {
        return root.inChat(s) === chat ? s : null;
    }

    // The command chat.toggleView: the other view of the session the slot
    // shows. Returns why it cannot, or "".
    function toggleView() {
        const s = root.linkedSession;
        if (root.panelType !== "terminal.view" && !root.chatLeaf) {
            return "this panel has no chat view (Open Chat opens one beside it)";
        }
        if (s === null) {
            return "this panel shows no session";
        }
        const toChat = !root.inChat(s);
        if (toChat && !root.chatAgents.includes(s.agent)) {
            return "the agent of this session has no chat";
        }
        if (root.otherUnavailable) {
            return root.chatLeaf ? "the terminal panel could not be made, so this session stays in the chat" : "the chat panel could not be made, so this session stays in the terminal";
        }
        root.viewFor = {
            "agent": s.agent,
            "id": s.id,
            "view": toChat ? "chat" : "terminal"
        };
        return "";
    }

    function sameSession(a, b) {
        return a !== null && b !== null && a !== undefined && b !== undefined && a.agent === b.agent && a.id === b.id;
    }

    function declared(name) {
        const value = root.shownPanel !== null ? root.shownPanel[name] : undefined;
        return typeof value === "number" && Number.isFinite(value) && value > 40 ? value : 40;
    }

    // The user pressed the right button at (x, y) of the slot, and the panel
    // did not take the press: a terminal whose program tracks the mouse owns
    // it (Shift takes it back), any other panel lets it through. The layout
    // view opens the panel menu.
    signal menuRequested(real x, real y)

    // Set while the slot has hidden `panel` for the other view: a panel that is
    // never hidden by the slot keeps its own `visible`.
    property bool panelHidden: false

    // A control of the header (Tab reached it) is not where the keyboard comes
    // back to: the slot takes the panel as its focus again once it is left.
    onActiveFocusChanged: {
        if (!root.activeFocus && root.panel !== null && root.panel.parent === body && !root.otherShown) {
            root.panel.focus = true;
        }
    }

    // The panels that exist, each in the slot, only the shown one visible. The
    // keyboard follows the shown panel when it was in the slot, and is not
    // taken into it otherwise.
    function arrange() {
        const had = root.activeFocus;
        const shown = root.shownPanel;
        const hidePanel = root.otherShown;
        if (root.panel !== null) {
            root.panel.parent = body;
            root.panel.anchors.fill = body;
            if (hidePanel || root.panelHidden) {
                root.panel.visible = !hidePanel;
            }
            // Focusing the slot focuses the panel.
            root.panel.focus = !hidePanel;
        }
        root.panelHidden = hidePanel;
        if (root.otherPanel !== null) {
            root.otherPanel.parent = body;
            root.otherPanel.anchors.fill = body;
            root.otherPanel.visible = hidePanel;
            root.otherPanel.focus = hidePanel;
        }
        if (had && shown !== null) {
            if (typeof shown.takeKeyboard === "function") {
                shown.takeKeyboard();
            } else {
                shown.forceActiveFocus();
            }
        }
    }

    onPanelChanged: arrange()
    onOtherPanelChanged: arrange()
    onShownPanelChanged: arrange()

    // The chat of a terminal asks for the terminal of its session ("Answer in
    // terminal"); a chat that is `panel` is heard by the layout node.
    Connections {
        target: root.chatLeaf ? null : root.otherPanel
        ignoreUnknownSignals: true

        function onTerminalRequested() {
            const session = root.linkedSession;
            root.viewFor = session === null ? null : {
                "agent": session.agent,
                "id": session.id,
                "view": "terminal"
            };
        }
    }

    onLinkedSessionChanged: {
        // No session (the source is being rebuilt) is no other session.
        if (root.linkedSession !== null && !root.sameSession(root.viewFor, root.linkedSession)) {
            root.viewFor = null;
        }
    }

    // A slot that a new one has displaced (the layout is published again)
    // no longer owns its panels: they are in the new slot, and the old one
    // must not write to them (`parent === body` in `when`).
    // `delayed`: the value is written when the event loop is idle, after the
    // `when` of the slot that a new one displaced has gone false. Written at
    // once, a source that is gone gives a null to the panel of the new slot.
    // One binding per link and per panel: the output of the source panel to the
    // input of the panel that is shown, null to the other one. Off while a
    // panel is missing; an output that is undefined (an uninitialised
    // `property var`) is written as null.
    Instantiator {
        model: root.links

        delegate: Binding {
            required property var modelData
            readonly property var source: root.resolveSource(modelData.from)

            target: root.panel
            property: modelData.input
            delayed: true
            restoreMode: Binding.RestoreNone
            value: !source || !source.panel ? null : root.forView(root.chatLeaf, source.panel[modelData.output] ?? null)
            readonly property bool active: root.panel !== null && root.panel.parent === body && source !== null && source.panel !== null
            when: active
            // `RestoreNone` leaves the last value when `when` goes false; a source
            // that is gone while the terminal is still ours must give it a null,
            // or it keeps the session to the end of the window.
            onActiveChanged: {
                if (!active && root.panel !== null && root.panel.parent === body) {
                    root.panel[modelData.input] = null;
                }
            }
        }
    }

    Instantiator {
        model: root.links

        delegate: Binding {
            required property var modelData
            readonly property var source: root.resolveSource(modelData.from)

            target: root.otherPanel
            property: modelData.input
            delayed: true
            restoreMode: Binding.RestoreNone
            value: !source || !source.panel ? null : root.forView(!root.chatLeaf, source.panel[modelData.output] ?? null)
            readonly property bool active: root.otherPanel !== null && root.otherPanel.parent === body && source !== null && source.panel !== null
            when: active
            // For a terminal only, as above: a chat keeps the session while
            // its source is rebuilt, or it would close and open it again.
            onActiveChanged: {
                if (!active && root.chatLeaf && root.otherPanel !== null && root.otherPanel.parent === body) {
                    root.otherPanel[modelData.input] = null;
                }
            }
        }
    }

    // Under the panel, which lies over it: the right button reaches this only
    // where the panel gave it up.
    MouseArea {
        objectName: "menuArea"
        anchors.fill: parent
        acceptedButtons: Qt.RightButton
        onPressed: mouse => root.menuRequested(mouse.x, mouse.y)
    }

    HoverHandler {
        id: hover
    }

    PanelHeader {
        id: header

        objectName: "panelHeader"
        slot: root
        anchors.top: parent.top
        anchors.left: parent.left
        anchors.right: parent.right
    }

    // The place of the panels: the slot under the header.
    Item {
        id: body

        anchors.top: header.bottom
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
    }

    Label {
        objectName: "placeholderText"
        anchors.fill: body
        anchors.leftMargin: 12
        anchors.rightMargin: 12
        // Small, so that a line fits the body at its least height (40).
        anchors.topMargin: Roost.theme.spaceSmall
        anchors.bottomMargin: Roost.theme.spaceSmall
        visible: root.panel === null
        textFormat: Text.PlainText
        text: root.error !== "" ? root.error : root.panelType
        font: Roost.theme.metaFont
        color: Roost.theme.textMuted
        wrapMode: Text.Wrap
        // A long reason in a low slot shows as many lines as fit (the text
        // elides by its height), the rest elided; the whole reason is in the tip.
        elide: Text.ElideRight
        horizontalAlignment: Text.AlignHCenter
        verticalAlignment: Text.AlignVCenter
        ToolTip.visible: placeholderHover.hovered && truncated
        ToolTip.text: text

        HoverHandler {
            id: placeholderHover
        }
    }
}
