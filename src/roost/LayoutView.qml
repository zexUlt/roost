import QtQuick
import QtQuick.Controls
import Roost.Api

// The layout of the window (design.md §6): builds the tree that roost::Shell
// publishes in `tree` out of splits, stacks of tabs and PanelSlots. Shell
// fills the slots with panels and writes their links; this item only shows
// them, keeps the slots by instance id and reports the sizes the user sets.
Item {
    id: view

    // The tree: {kind: "split", horizontal, children, sizes}, {kind: "tabs",
    // active, children} or {kind: "leaf", instance, panel}. A size is a
    // number of pixels, 0 for the rest. null: nothing is built.
    property var tree: null
    // How narrow and how low the layout may get: what the root node needs
    // (design.md §6); the window takes it as its own minimum.
    readonly property real minimumWidth: rootNode.minWidth + view.stripRoom
    readonly property real minimumHeight: rootNode.minHeight
    // The lists of sessions are hidden: collapsed, not closed. Read-only; the
    // command `layout.toggleLists` hides them and shows them again.
    readonly property bool listsHidden: view.tree !== null && view.tree.listsHidden === true
    // The panel types that are lists of sessions, as Shell works them out.
    property var listTypes: []
    // The panel types that are not a terminal although they take a session
    // (the chat, the artifacts): the keyboard of a list does not go there when
    // a terminal is fed. Written by C++ from the key `companion`.
    property var companionTypes: []
    // The ids of the agents that have a chat; written by the window.
    property var chatAgents: []
    // Instance id -> the view (terminal or chat) that the person chose for a
    // session of the slot ("Answer in terminal", chat.toggleView); written by
    // the slots, and it outlives them: a layout that is published again makes
    // new slots. It goes with the leaf (`onTreeChanged`): a new leaf may get
    // the same instance id.
    readonly property var viewAsked: ({})
    // The strip the hidden lists collapse into: `stripWidth` wide, at the edge
    // of the layout where the lists were (the end when the first hidden list
    // comes after the first shown panel in the document), the gap of the
    // cards between it and them. `stripRoom` is what it takes off the layout.
    readonly property int stripWidth: 42
    readonly property int stripRoom: view.listsHidden ? view.stripWidth + Roost.theme.panelGap : 0
    readonly property bool stripAtEnd: {
        const leaves = [];
        const walk = node => {
            if (node.kind === "leaf") {
                leaves.push(node);
            }
            for (const child of node.children ?? []) {
                walk(child);
            }
        };
        if (view.tree !== null) {
            walk(view.tree);
        }
        const isList = leaf => view.listTypes.includes(leaf.panel);
        return leaves.findIndex(isList) > leaves.findIndex(leaf => !isList(leaf));
    }
    // The room at the bottom that the shell area takes (ShellArea.qml): the
    // panels that touch the bottom edge of the layout, except the list at its
    // left edge, end that much higher and the area lies in the place left.
    property real bottomReserve: 0
    // The instance of the list at the left edge of the layout, whose card
    // keeps the whole height; "" when the lists are hidden or none is there.
    readonly property string leftListInstance: {
        const find = node => {
            if (node === null) {
                return "";
            }
            if (node.kind === "leaf") {
                return view.listTypes.includes(node.panel) ? node.instance : "";
            }
            if (node.kind === "tabs") {
                return "";
            }
            // Under a vertical split no list reaches the bottom edge: the area takes the whole width.
            return node.horizontal ? find(node.children[0]) : "";
        };
        return view.listsHidden ? "" : find(view.tree);
    }
    // Where the shell area starts and ends across the layout: under the
    // work area, so past the list at the left edge or the strip of the hidden
    // lists.
    readonly property real workLeft: {
        if (view.leftListInstance === "") {
            return view.stripAtEnd ? 0 : view.stripRoom;
        }
        const slot = view.slotOf(view.leftListInstance);
        // Past the divider of 1 px right of the list (SplitNode.handleSize):
        // it goes on down beside the area and can still be dragged there.
        return slot === null || !slot.visible ? 0 : slot.mapToItem(view, slot.width, 0).x + 1;
    }
    readonly property real workRight: view.stripAtEnd ? view.stripRoom : 0

    // Whether the node at `path` has its bottom edge on the bottom edge of the
    // layout: it is the last child of every split above it that stacks its
    // children one under the other.
    function touchesBottom(path) {
        let node = view.tree;
        for (const index of path) {
            if (node === null || node.kind === "leaf") {
                return false;
            }
            if (node.kind === "split" && !node.horizontal && index !== node.children.length - 1) {
                return false;
            }
            node = node.children[index];
        }
        return true;
    }

    // Instance id -> its PanelSlot; replaced as a whole when a slot comes or
    // goes, so that a binding that reads it follows.
    property var slots: ({})

    // A slot is built. Emitted before the slot is registered: Shell hands it
    // its panel first, so that a link never sees a slot without one.
    signal slotCreated(var slot)
    // The user finished resizing a split: `path` is the child indices from the
    // root to the split, `sizes` one number per child, 0 for the rest.
    signal splitResized(var path, var sizes)
    // The command sessions.search ran: the window opens the palette on the
    // sessions.
    signal sessionSearchRequested
    // The user chose a tab of a stack: `path` is the child indices from the
    // root to the stack, `index` the tab.
    signal tabChosen(var path, int index)
    // The next or previous tab command picks a tab of a stack: the stack at
    // `path` (TabNode) shows `index` as if the user clicked it.
    signal tabStepped(var path, int index)
    // An edit of the layout, for the shell to apply: the action (splitRight,
    // splitDown, openChat, intoTabs, outOfTabs, moveLeft, moveRight, moveUp, moveDown,
    // rotate, swap, tabLeft, tabRight, close, toggleLists, editLinks, setLink,
    // undo, reset) and its
    // arguments, `instance` among them. See roost::Shell::OnLayoutEdit.
    signal layoutEdit(string action, var args)

    // The panel types that "Split with…" offers; written by the shell.
    property var panelTypes: []
    // The panel types that have inputs: only they have links to edit.
    property var panelsWithInputs: []
    // The names of the panel types, id -> title: "Split with…" shows them.
    property var panelTypeTitles: ({})
    // The panel types of experimental plugins: "Split with…" marks them.
    property var experimentalPanelTypes: []
    // There is a layout edit to undo; written by the shell.
    property bool canUndo: false
    // The instance id of the panel that had the keyboard last, "" if none.
    property string lastFocused: ""
    // The panel that takes the keyboard when its slot is there, "" if none.
    property string pendingFocus: ""
    // The first leaf that waits to take the keyboard at start, "" if none.
    property string startFocus: ""
    // The bottom area (BottomPanelArea) the layout sits above, or null: its
    // panel is one of those the focus commands go to.
    property Item bottomArea: null
    // The shell area (ShellArea.qml) under the work area, or null: no panel of
    // the layout, but the focus commands go to it as to the bottom area.
    property Item shellArea: null
    // The keyboard is in the shell area (it holds the ring, as `focused` of
    // the area says): the layout commands have no panel to act on.
    readonly property bool shellFocused: shellArea !== null && shellArea.focused
    // The keyboard is in the bottom area or the shell area: it has the ring,
    // no card has it.
    readonly property bool bottomFocused: (bottomArea !== null && bottomArea.focused) || shellFocused
    // Instance id -> when the panel had the keyboard last (a counter); the
    // tie of the focus by direction goes to the panel with the highest.
    property var focusedAt: ({})
    property int focusClock: 0

    onLastFocusedChanged: {
        if (view.lastFocused !== "") {
            view.focusClock += 1;
            view.focusedAt[view.lastFocused] = view.focusClock;
        }
    }

    // A new layout may have no panel of `lastFocused`. A close of the shell
    // names the neighbour that takes the keyboard (`pendingFocus`), and the ring
    // goes with it. A layout that is replaced names none: the ring goes to its
    // first panel, as the keyboard does at start, and the keyboard follows when
    // the slot that had it is deleted and left it nowhere.
    onTreeChanged: {
        // At once, before a later tree can give the id to a new leaf.
        for (const id of Object.keys(view.viewAsked)) {
            if (view.tree === null || view.stackAbove(view.tree, id, []) === null) {
                delete view.viewAsked[id];
            }
        }
        Qt.callLater(view.keepRing);
    }

    function keepRing() {
        if (view.lastFocused === "" || view.pendingFocus !== "" || view.holdsLastFocused(view.tree)) {
            return;
        }
        let leaf = view.tree;
        while (leaf !== null && leaf.kind !== "leaf") {
            leaf = leaf.children[leaf.kind === "tabs" ? Math.min(leaf.active ?? 0, leaf.children.length - 1) : 0] ?? null;
        }
        view.lastFocused = leaf !== null ? leaf.instance : "";
        Qt.callLater(view.returnKeyboard);
    }

    // The keyboard is nowhere (no item, the window itself, or an item of the
    // layout above the slots: the node that held the focus scope of a slot
    // that is gone) and the ring is on a panel of the layout: the panel takes
    // the keyboard. A popup that holds it keeps it.
    function returnKeyboard() {
        if (view.lastFocused === "" || view.pendingFocus !== "" || !view.holdsLastFocused(view.tree)) {
            return;
        }
        const focused = view.Window.activeFocusItem;
        let inView = false;
        let inSlot = false;
        for (let item = focused; item !== null && !inView; item = item.parent) {
            inSlot = inSlot || item.objectName === "panelSlot" || item.objectName === "shellPanel";
            inView = item === view;
        }
        if (focused === null || focused === view.Window.contentItem || (inView && !inSlot)) {
            view.focusInstance(view.lastFocused);
        }
    }

    function keyboardInSlot() {
        for (let item = view.Window.activeFocusItem; item !== null; item = item.parent) {
            if (item.objectName === "panelSlot" || item.objectName === "shellPanel") {
                return true;
            }
        }
        return false;
    }

    // The `keepKeyboard` of an edit from the header of `slot` (a key command has
    // none): "" if the slot holds the keyboard (the edit gives it where it
    // always does: the edited panel, the neighbour of a closed one), else the
    // panel of the keyboard, "-" if it is in no panel.
    function keepKeyboardFor(slot) {
        return slot.activeFocus ? "" : (view.bottomFocused || !view.keyboardInSlot() ? "-" : view.lastFocused);
    }

    function slotOf(instance) {
        return view.slots[instance] ?? null;
    }

    function registerSlot(slot) {
        const copy = Object.assign({}, view.slots);
        copy[slot.instanceId] = slot;
        view.slots = copy;
        if (view.pendingFocus === slot.instanceId) {
            Qt.callLater(view.applyPendingFocus);
        }
    }

    function unregisterSlot(slot) {
        if (view.slots[slot.instanceId] !== slot) {
            return;
        }
        const copy = Object.assign({}, view.slots);
        delete copy[slot.instanceId];
        view.slots = copy;
        Qt.callLater(view.returnKeyboard);
    }

    // The panel the layout commands act on: the one that has the keyboard,
    // else the one that had it last, else the first one. "" without a layout.
    function targetInstance() {
        // The shell area is no panel of the layout: no target.
        if (view.shellFocused) {
            return "";
        }
        // The button of the strip is in no slot: with the keyboard on it, the
        // command (toggleLists) is aimed at the first list, so that the list
        // that comes back takes the keyboard. Its slot may not be shown yet.
        if (stripButton.activeFocus) {
            const list = view.firstLeaf(view.tree, view.listTypes, false);
            if (list !== null) {
                return list.instance;
            }
        }
        for (const id of Object.keys(view.slots)) {
            if (view.slots[id].activeFocus) {
                return id;
            }
        }
        if (view.lastFocused !== "" && view.slotOf(view.lastFocused) !== null) {
            return view.lastFocused;
        }
        const leaf = view.firstLeaf(view.tree, null);
        return leaf !== null ? leaf.instance : "";
    }

    // What can be done with the panel: it is in a stack of tabs (inTabs), it has
    // a sibling in a split to be put in tabs with (canIntoTabs), a tab with a
    // button on its left or right in the stack (canTabLeft, canTabRight), it is
    // not the last panel (canClose), it takes inputs (hasInputs); `others` are
    // the other panels of the window, for "Swap with…".
    function describe(instance) {
        const info = {
            inTabs: false,
            canIntoTabs: false,
            canTabLeft: false,
            canTabRight: false,
            canClose: false,
            canMoveLeft: false,
            canMoveRight: false,
            canMoveUp: false,
            canMoveDown: false,
            canRotate: false,
            hasInputs: false,
            others: []
        };
        let leaves = 0;
        // The nodes from the root down to the parent of a node.
        const above = [];
        const walk = (node, parent) => {
            if (node.kind === "leaf") {
                leaves += 1;
                if (node.instance === instance) {
                    info.hasInputs = view.panelsWithInputs.includes(node.panel);
                    if (parent !== null) {
                        info.inTabs = parent.kind === "tabs";
                        info.canIntoTabs = parent.kind === "split" && parent.children.length > 1;
                        if (info.inTabs) {
                            const at = parent.children.findIndex(child => child.instance === instance);
                            // The tabs of hidden lists have no button: MoveTab steps over them.
                            const hasButton = child => child.hidden !== true;
                            info.canTabLeft = parent.children.slice(0, at).some(hasButton);
                            info.canTabRight = parent.children.slice(at + 1).some(hasButton);
                        }
                    }
                    view.describeMoves(info, node, above);
                } else {
                    info.others.push({
                        instance: node.instance,
                        panel: node.panel
                    });
                }
                return;
            }
            above.push(node);
            for (const child of node.children) {
                walk(child, node);
            }
            above.pop();
        };
        if (view.tree !== null) {
            walk(view.tree, null);
        }
        info.canClose = leaves > 1;
        return info;
    }

    // Fills the move and turn entries of `info` for the leaf `leaf` that has
    // the nodes `above` over it, the root first. As roost::MovePanel and
    // roost::RotateSplit decide: a leaf in a split moves where a neighbour is
    // in that split, or into a parent split that runs that way; a split is
    // turned when there is one above the leaf.
    function describeMoves(info, leaf, above) {
        info.canRotate = above.some(node => node.kind === "split");
        if (above.length === 0 || above[above.length - 1].kind !== "split") {
            return;
        }
        const parent = above[above.length - 1];
        const grand = above.length > 1 ? above[above.length - 2] : null;
        const index = parent.children.findIndex(child => child.kind === "leaf" && child.instance === leaf.instance);
        const can = (sideways, step) => {
            if (parent.horizontal === sideways && index + step >= 0 && index + step < parent.children.length) {
                return true;
            }
            return grand !== null && grand.kind === "split" && grand.horizontal === sideways;
        };
        info.canMoveLeft = can(true, -1);
        info.canMoveRight = can(true, 1);
        info.canMoveUp = can(false, -1);
        info.canMoveDown = can(false, 1);
    }

    // The working directory of the session `ref`, {agent, id}, in
    // Roost.sessions; "" if it is not listed (the home directory).
    function sessionDirectory(ref) {
        if (!ref || Roost.sessions === null) {
            return "";
        }
        for (let row = 0; row < Roost.sessions.rowCount(); ++row) {
            const at = Roost.sessions.index(row, 0);
            if (Roost.sessions.data(at, Qt.UserRole) === ref.agent && Roost.sessions.data(at, Qt.UserRole + 1) === ref.id) {
                return Roost.sessions.data(at, Qt.UserRole + 3) ?? "";
            }
        }
        return "";
    }

    // The directory that a shell split off the panel `instance` starts in: the
    // directory of the session the panel shows (a terminal's `session`, a
    // list's `selected`), or the one of a shell panel; "" without either.
    function directoryOf(instance) {
        const slot = view.slotOf(instance);
        const panel = slot !== null ? slot.shownPanel : null;
        if (panel === null) {
            return "";
        }
        const ref = panel.session ?? panel.selected ?? null;
        if (ref) {
            return view.sessionDirectory(ref);
        }
        return typeof panel.cwd === "string" ? panel.cwd : "";
    }

    // Asks the shell for the edit on `instance`, the target of the commands
    // if empty.
    function edit(action, args, instance) {
        let target = instance ?? "";
        if (target === "" && view.shellFocused) {
            // Only the edits of the whole layout act with the keyboard in the
            // shell area; the lists go by the first one, as from the strip.
            if (action === "toggleLists") {
                target = view.firstLeaf(view.tree, view.listTypes, false)?.instance ?? "";
            } else if (!["undo", "redo", "reset"].includes(action)) {
                return;
            }
        }
        if (target === "") {
            target = view.targetInstance();
        }
        // The slot of the terminal already shows the chat of the session (the
        // setting `openInChat`): the keyboard goes there, no second chat.
        if (action === "openChat") {
            // A chat slot that shows its terminal is the chat again.
            const own = view.sessionSlotOf(target);
            if (own !== null && own.chatLeaf && own.otherShown) {
                own.viewFor = null;
                own.forceActiveFocus();
                return;
            }
            const shown = view.chatShownInTerminalSlot(target);
            if (shown !== null) {
                shown.forceActiveFocus();
                return;
            }
        }
        // "Split with… Shell" starts in the directory of the session of the
        // panel that is split; the layout keeps it as the state of the new one.
        const splitType = args?.panel || (view.slotOf(target)?.panelType ?? "");
        const shellSplit = ["splitRight", "splitDown"].includes(action) && splitType === "terminal.shell";
        view.layoutEdit(action, Object.assign({}, args, shellSplit ? {
            cwd: view.directoryOf(target)
        } : {}, {
            instance: target
        }));
    }

    // Whether a popup of this window is open and takes the keyboard: a dialog,
    // the palette, a menu. Tested by what is on screen, not by where the focus
    // is: a window that is not active (the usual case of a run from outside,
    // or the Settings window in front) has no active focus item, and the
    // dialog is open all the same. A popup in the overlay is a child of
    // `Overlay.overlay` while it is visible; the ones that take the keyboard
    // have `focus` (a Dialog, the palette, a Menu: the PanelMenu is no modal
    // popup, `modal` is false, but it is the one that edits the panel it was
    // opened on); the dimmer and a ToolTip have none. Not the notion of the
    // key block (KeyMatcher::InOverlay tests the item with the keyboard).
    function popupOpen() {
        const overlay = Overlay.overlay;
        if (overlay === null || overlay === undefined) {
            return false;
        }
        return overlay.children.some(child => child.visible && child.focus);
    }

    // A command that edits the layout or moves the keyboard, the one place
    // that refuses it while a popup is open: a dialog does not see an edit
    // made under it (the link editor shows the panel it was opened for), a
    // command that moves the keyboard takes it out of the dialog, and the keys
    // that run the commands are blocked there, so the runs from outside
    // (roostd, a plugin) must be too. The refusal is a thrown error, as that
    // of the commands of the list (`listCommand`). The menu of a panel and the
    // dialogs edit with `edit`: they are not commands.
    function guarded(run) {
        return args => {
            if (view.popupOpen()) {
                throw new Error("a dialog or menu is open: close it first");
            }
            return run(args);
        };
    }

    // The keyboard goes to the panel as soon as its slot is there: an edit
    // makes slots, and the panel it names may not have one yet.
    function focusInstance(instance) {
        view.pendingFocus = instance;
        Qt.callLater(view.applyPendingFocus);
    }

    function applyPendingFocus() {
        // A popup that takes the keyboard keeps it while it is open (the link
        // editor, a dialog of the window, the bug report too): the panel takes
        // it when the popup closes (pendingKeyboard below). Else a panel made
        // by an edit just before the dialog opened takes the keyboard out of
        // it, and the keys of the table run under it.
        if (view.popupOpen()) {
            return;
        }
        // A slot of a list that comes back is shown a moment after the edit:
        // PanelSlot asks again when it is shown and has a width. Any other
        // slot, hidden or not, takes the request now: a list that stays
        // collapsed would keep it and take the keyboard from a later click.
        const slot = view.slotOf(view.pendingFocus);
        const coming = slot !== null && !view.listsHidden && view.listTypes.includes(slot.panelType);
        if (slot !== null && (!coming || (slot.visible && slot.width > 0))) {
            view.pendingFocus = "";
            slot.forceActiveFocus();
        }
    }

    // The first leaf of the layout takes the keyboard at start, once the window
    // has none in it. (Not by `focus`: a Loader is a focus scope, and the leaf
    // and the nodes above it are made one after another.) It runs late, and
    // here: the layout may be replaced before, and the slot that asked, still
    // waiting to be deleted, must not take it.
    function takeKeyboardAtStart(instance) {
        view.startFocus = instance;
        Qt.callLater(view.applyStartFocus);
    }

    function applyStartFocus() {
        const instance = view.startFocus;
        view.startFocus = "";
        // The first leaf by position, shown or not.
        let leaf = view.tree;
        while (leaf !== null && leaf.kind !== "leaf") {
            leaf = leaf.children[0] ?? null;
        }
        const slot = view.slotOf(instance);
        if (slot === null || leaf === null || leaf.instance !== instance) {
            return;
        }
        const focused = view.Window.activeFocusItem;
        if (focused === null || focused === view.Window.contentItem) {
            slot.forceActiveFocus();
        }
    }

    // The link editor shows the state the shell worked out for a panel.
    function openLinkEditor(state) {
        linkEditor.show(state);
    }

    // The slots whose panels are fed by the panel of `instance`.
    function fedBy(instance) {
        const fed = [];
        for (const id of Object.keys(view.slots)) {
            const slot = view.slots[id];
            if (slot.links.some(link => link.from === instance)) {
                fed.push(slot);
            }
        }
        return fed;
    }

    // The keyboard goes to the panel fed by the list `instance`, if it has one:
    // the one that shows a terminal first (a chat beside it, or the chat that
    // the terminal slot shows, is where the keyboard must not land when the
    // person opens a session), then the slot of a terminal, then any.
    function focusFed(instance) {
        const fed = fedBy(instance).filter(slot => slot.panel !== null);
        const slot = fed.find(candidate => !view.companionTypes.includes(candidate.shownType)) ?? fed.find(candidate => !view.companionTypes.includes(candidate.panelType)) ?? fed[0];
        if (slot !== undefined) {
            slot.forceActiveFocus();
        }
    }

    // The slot of the panel that takes the session for the panel `instance`:
    // the panel is the one with the keyboard if it takes a session, else the
    // one that a list with the keyboard feeds, else the first in the tree that
    // takes a session: the choice of OpenChat (layout_commands.cpp). Or null.
    function sessionSlotOf(instance) {
        const own = view.slotOf(instance);
        if (own === null) {
            return null;
        }
        const takesSession = slot => slot.links.some(link => link.input === "session");
        const firstTaking = node => {
            if (node === null) {
                return null;
            }
            if (node.kind === "leaf") {
                const slot = view.slotOf(node.instance);
                return slot !== null && takesSession(slot) ? slot : null;
            }
            for (const child of node.children) {
                const found = firstTaking(child);
                if (found !== null) {
                    return found;
                }
            }
            return null;
        };
        const fed = fedBy(instance).filter(slot => takesSession(slot));
        return takesSession(own) ? own : (fed.find(slot => !view.companionTypes.includes(slot.panelType)) ?? fed[0] ?? firstTaking(view.tree));
    }

    // The terminal slot that shows the chat of the session of the panel
    // `instance` (the setting `openInChat` is on, or the person chose it), or
    // null; the slot is `sessionSlotOf`.
    function chatShownInTerminalSlot(instance) {
        const target = view.sessionSlotOf(instance);
        return target !== null && !view.companionTypes.includes(target.panelType) && target.shownType === "chat.view" ? target : null;
    }

    // The command chat.toggleView: the slot of the session of the panel with
    // the keyboard shows the other view of it. The refusal is a thrown
    // error, as that of `guarded`: the strip says why. The keyboard stays in the
    // slot (`PanelSlot.arrange`).
    function toggleChatView() {
        const target = view.sessionSlotOf(view.targetInstance());
        if (target === null) {
            throw new Error("no panel here shows a session");
        }
        const why = target.toggleView();
        if (why !== "") {
            throw new Error(why);
        }
    }

    // Why the slot cannot show the other view of its session, "" if it can: for
    // chat.toggleView and the button of the header (`PanelSlot.switchRefusal`).
    function viewRefusal(slot) {
        const session = slot.linkedSession;
        if (slot.chatLeaf && !slot.otherShown && view.terminalElsewhere(slot, session)) {
            const panel = Object.values(view.slots).some(one => one.panelType === "terminal.view" && one.sameSession(one.linkedSession, session));
            return panel ? "the chat beside the terminal has no other view (use Switch Between Chat and Terminal in the terminal panel)" : "another chat panel already shows the terminal of this session (switch that panel back to the chat first)";
        }
        // The other view of a plugin that is not loaded would be no panel.
        if (slot.hasOtherView && !slot.otherShown && session !== null && !view.panelTypes.includes(slot.otherType)) {
            return "there is no panel type " + slot.otherType + ": is the plugin " + slot.otherType.split(".")[0] + " disabled?";
        }
        if (!slot.hasOtherView) {
            return "this panel has no chat view (Open Chat opens one beside it)";
        }
        if (session === null) {
            return "this panel shows no session";
        }
        if (!slot.inChat(session) && !view.chatAgents.includes(session.agent)) {
            return "the agent of this session has no chat";
        }
        if (slot.otherUnavailable) {
            return slot.chatLeaf ? "the terminal panel could not be made, so this session stays in the chat" : "the chat panel could not be made, so this session stays in the terminal";
        }
        return "";
    }

    // The commands chat.model, chat.effort, chat.context and chat.usage: a
    // card of the chat with the keyboard, else of a chat of its session. Not of
    // another session: the choice would change that one. The plan limits are of
    // the account, so any chat shows them. The refusal is a thrown error, as
    // above.
    function openChatCard(card) {
        const own = view.targetInstance();
        const home = view.sessionSlotOf(own);
        const chats = Object.values(view.slots).filter(one => one.visible && one.shownType === "chat.view" && one.shownPanel !== null);
        const slot = chats.find(one => one === view.slotOf(own)) ?? chats.find(one => one === home) ?? chats.find(one => home !== null && one.sameSession(one.shownPanel.session, home.linkedSession)) ?? (card === "usage" ? chats[0] : undefined);
        if (slot === undefined) {
            throw new Error("no chat of this session is shown; run Open Chat first");
        }
        const why = slot.shownPanel.openCard(card);
        if (why !== "") {
            throw new Error(why);
        }
    }

    // Whether a slot other than `own` is the terminal of `session`: a
    // terminal.view leaf, or a chat that shows its terminal.
    function terminalElsewhere(own, session) {
        return Object.values(view.slots).some(slot => slot !== own && (slot.panelType === "terminal.view" || slot.shownType === "terminal.view") && slot.sameSession(slot.linkedSession, session));
    }

    // Whether a terminal.view leaf shows the terminal of `session`, not its
    // chat.
    function terminalLeafShows(session) {
        return Object.values(view.slots).some(slot => slot.panelType === "terminal.view" && !slot.inChat(slot.linkedSession) && slot.sameSession(slot.linkedSession, session));
    }

    // "Answer in terminal" of the chat panel `instance`: the terminal slots
    // that show the chat of its session show the terminal instead; with no
    // terminal of it anywhere, the chat shows it in place and takes the
    // keyboard.
    function showTerminalOf(instance) {
        const chat = view.slotOf(instance);
        const session = chat !== null && chat.panel !== null ? (chat.panel.session ?? null) : null;
        if (session === null) {
            return;
        }
        for (const id of Object.keys(view.slots)) {
            const slot = view.slots[id];
            if (slot !== chat && !view.companionTypes.includes(slot.panelType) && slot.shownType === "chat.view" && slot.sameSession(slot.linkedSession, session)) {
                slot.viewFor = {
                    "agent": session.agent,
                    "id": session.id,
                    "view": "terminal"
                };
            }
        }
        if (chat.panelType === "chat.view" && !view.terminalElsewhere(chat, session)) {
            chat.viewFor = {
                "agent": session.agent,
                "id": session.id,
                "view": "terminal"
            };
            chat.forceActiveFocus();
        }
    }

    // The list that fed the panel of `instance` its session (the link of the
    // input `session`: the list that `focusFed` and `reopenFed` act for) asks
    // whether to remove or respawn `session`: `method` is its function
    // `askRemove` or `askRespawn`. A panel fed by no list, or by a panel that
    // has no such function, gets nothing: the key does nothing there.
    function askFrom(instance, method, session) {
        const slot = view.slotOf(instance);
        if (slot === null) {
            return;
        }
        const link = slot.links.find(candidate => candidate.input === "session");
        const source = link === undefined ? null : view.slotOf(link.from);
        if (source !== null && source.panel !== null && typeof source.panel[method] === "function") {
            source.panel[method](session);
        }
    }

    function reopenFed(instance, session) {
        for (const slot of fedBy(instance)) {
            for (const panel of [slot.panel, slot.otherPanel]) {
                if (panel !== null && typeof panel.reopenWhenEnded === "function") {
                    panel.reopenWhenEnded(session);
                }
            }
        }
    }

    // Whether the panel that had the keyboard last (`lastFocused`) is in
    // `node`: the ring of the focus is on the card of that node.
    function holdsLastFocused(node) {
        if (node === null || view.lastFocused === "") {
            return false;
        }
        if (node.kind === "leaf") {
            return node.instance === view.lastFocused;
        }
        return node.children.some(child => view.holdsLastFocused(child));
    }

    // The first leaf of one of the types (any type for null) whose slot is
    // shown: a leaf on a tab that is not shown cannot take the keyboard.
    function firstLeaf(node, types, shownOnly = true) {
        if (node === null) {
            return null;
        }
        if (node.kind === "leaf") {
            if (types !== null && !types.includes(node.panel)) {
                return null;
            }
            const slot = view.slotOf(node.instance);
            return slot !== null && (!shownOnly || slot.visible) ? node : null;
        }
        for (const child of node.children) {
            const found = firstLeaf(child, types, shownOnly);
            if (found !== null) {
                return found;
            }
        }
        return null;
    }

    // The list that `slot` is, or the list that feeds it (the link of any of
    // its inputs): a linked list on a tab that is not shown is skipped (the
    // keyboard cannot land in it), as is a link from a panel that is not a
    // list. Null when the slot has none.
    function listOfSlot(slot) {
        if (view.listTypes.includes(slot.panelType)) {
            return slot;
        }
        for (const link of slot.links) {
            const source = view.slotOf(link.from);
            if (source !== null && source.panel !== null && source.visible && view.listTypes.includes(source.panelType)) {
                return source;
            }
        }
        return null;
    }

    // The list the keyboard belongs to: the list that has it, or the list that
    // feeds the panel that has it (`listOfSlot`). With `fallback` (the default)
    // the first list of the layout when the keyboard is in neither; null when
    // there is no list (with no `fallback`: when the keyboard is not in a list
    // or a terminal linked to one).
    function listOfKeyboard(fallback = true) {
        for (const id of Object.keys(view.slots)) {
            const slot = view.slots[id];
            if (!slot.activeFocus) {
                continue;
            }
            const list = view.listOfSlot(slot);
            if (list !== null) {
                return list;
            }
        }
        if (!fallback) {
            return null;
        }
        const leaf = view.firstLeaf(view.tree, view.listTypes);
        return leaf === null ? null : view.slotOf(leaf.instance);
    }

    // The list whose sessions the palette of the window searches and opens: the
    // list of the keyboard; when the keyboard is in no panel (the field of the
    // top strip has it), the list of the panel that had it last; else the
    // first list of the layout. Null when the lists are hidden or none is
    // loaded: the sessions have no list to open in.
    function listForSearch() {
        if (view.listsHidden) {
            return null;
        }
        let list = view.listOfKeyboard(false);
        if (list === null && view.lastFocused !== "") {
            const last = view.slotOf(view.lastFocused);
            list = last === null ? null : view.listOfSlot(last);
        }
        if (list === null) {
            list = view.listOfKeyboard();
        }
        return list !== null && list.panel !== null && typeof list.panel.searchSessions === "function" ? list : null;
    }

    // Moves the keyboard to the list: the list that feeds the panel that has
    // it, or the first list of the layout. In a list it does nothing.
    function focusList() {
        const slot = view.listOfKeyboard();
        if (slot !== null && !slot.activeFocus) {
            slot.forceActiveFocus();
        }
    }

    // The panels the focus commands go between, with their rectangles in the
    // coordinates of the view: the slots whose panel is loaded and on screen (a
    // tab that is not shown, a hidden list and a slot with no room are out) and
    // the panel of the bottom area while it is open (instance "", `bottom`).
    function visiblePanels() {
        const panels = [];
        for (const id of Object.keys(view.slots)) {
            const slot = view.slots[id];
            if (slot.panel === null || !slot.visible || slot.width <= 0 || slot.height <= 0) {
                continue;
            }
            const at = slot.mapToItem(view, 0, 0);
            panels.push({
                instance: id,
                bottom: false,
                shell: false,
                x: at.x,
                y: at.y,
                width: slot.width,
                height: slot.height
            });
        }
        const area = view.bottomArea;
        if (area !== null && area.open && area.visible && area.panel.item !== null) {
            const at = area.mapToItem(view, 0, 0);
            panels.push({
                instance: "",
                bottom: true,
                shell: false,
                x: at.x,
                y: at.y,
                width: area.width,
                height: area.height
            });
        }
        const shell = view.shellArea;
        if (shell !== null && shell.open && shell.visible && shell.height > 0) {
            const at = shell.mapToItem(view, 0, 0);
            panels.push({
                instance: "@shell",
                bottom: false,
                shell: true,
                x: at.x,
                y: at.y,
                width: shell.width,
                height: shell.height
            });
        }
        return panels;
    }

    // The panel of `panels` the keyboard is in, else the one the layout
    // commands act on (targetInstance); undefined if that one is not on screen.
    function currentPanel(panels) {
        if (view.shellFocused) {
            return panels.find(panel => panel.shell === true);
        }
        const area = view.bottomArea;
        for (let item = view.Window.activeFocusItem; area !== null && item !== null; item = item.parent) {
            if (item === area) {
                return panels.find(panel => panel.bottom);
            }
        }
        const target = view.targetInstance();
        return panels.find(panel => !panel.bottom && !panel.shell && panel.instance === target);
    }

    function takeKeyboard(panel) {
        if (panel.shell === true) {
            view.shellArea.terminal.forceActiveFocus();
        } else if (panel.bottom) {
            view.bottomArea.panel.item.forceActiveFocus();
        } else {
            view.slotOf(panel.instance).forceActiveFocus();
        }
    }

    // Moves the keyboard to the panel in the direction (dx, dy: a step of the
    // axes, -1 left or up): the panel that touches the edge of the current one
    // on that side and overlaps it on the other axis; of several, the one that
    // had the keyboard last. At the edge of the window nothing happens.
    function focusDirection(dx, dy) {
        const panels = view.visiblePanels();
        const from = view.currentPanel(panels);
        if (from === undefined) {
            return;
        }
        // Pixels that rounding and the line of a divider may leave between
        // two panels that touch.
        const slack = 2;
        const found = [];
        for (const panel of panels) {
            if (panel === from) {
                continue;
            }
            const gap = dx > 0 ? panel.x - (from.x + from.width) : dx < 0 ? from.x - (panel.x + panel.width) : dy > 0 ? panel.y - (from.y + from.height) : from.y - (panel.y + panel.height);
            const overlap = dx !== 0 ? Math.min(panel.y + panel.height, from.y + from.height) - Math.max(panel.y, from.y) : Math.min(panel.x + panel.width, from.x + from.width) - Math.max(panel.x, from.x);
            if (gap >= -slack && overlap > slack) {
                found.push({
                    panel: panel,
                    gap: gap
                });
            }
        }
        if (found.length === 0) {
            return;
        }
        const nearest = Math.min(...found.map(entry => entry.gap));
        let best = null;
        for (const entry of found) {
            if (entry.gap > nearest + slack) {
                continue;
            }
            const stamp = view.focusedAt[entry.panel.instance] ?? 0;
            if (best === null || stamp > best.stamp) {
                best = {
                    panel: entry.panel,
                    stamp: stamp
                };
            }
        }
        view.takeKeyboard(best.panel);
    }

    // Moves the keyboard to the next panel (step 1) or the previous one (-1) in
    // reading order, top to bottom and left to right, the bottom area last; it
    // wraps. Without a current panel on screen the first (the last for -1).
    function focusStep(step) {
        const panels = view.visiblePanels();
        if (panels.length === 0) {
            return;
        }
        // Tops that differ by a few pixels (a card, a divider) are one row.
        panels.sort((a, b) => Math.abs(a.y - b.y) > 4 ? a.y - b.y : a.x - b.x);
        const from = view.currentPanel(panels);
        const at = from === undefined ? -1 : panels.indexOf(from);
        const to = at < 0 ? (step > 0 ? 0 : panels.length - 1) : (at + step + panels.length) % panels.length;
        view.takeKeyboard(panels[to]);
    }

    // Opens the form of a new session in the list of the keyboard (the same one
    // as focusList): the keyboard goes to its Task field. The lists hidden:
    // nothing happens, as with focusList there is no list to open it in. A list
    // panel without openNewForm (another plugin's list type) is skipped.
    function newSession() {
        if (view.listsHidden) {
            return;
        }
        const slot = view.listOfKeyboard();
        if (slot !== null && slot.panel !== null && typeof slot.panel.openNewForm === "function") {
            slot.panel.openNewForm();
        }
    }

    // The slot that has the keyboard, null when none has it (a dialog, the
    // bottom area, a window that is not active).
    function slotWithKeyboard() {
        for (const id of Object.keys(view.slots)) {
            if (view.slots[id].activeFocus) {
                return view.slots[id];
            }
        }
        return null;
    }

    // The commands of the list (the plugin `sessions`, design.md §16) run in the
    // list of the keyboard: the list that has the keyboard, or the list that
    // feeds the panel that has it. The list does the command (`listCommand` of
    // its panel). The commands that act on a row or a category (`rowCommands`)
    // need the keyboard in a list or in a terminal that a list feeds: with the
    // keyboard in a list the command is for the row under its cursor, in the
    // terminal for the session it shows (the keyboard stays there, but for the
    // commands that open a field of the list: category, rename, which take it);
    // with the keyboard elsewhere (the bottom area, a dialog) they do nothing,
    // as `claude.remove` and `claude.respawn` do. The view commands (the rest)
    // fall back to the first list of the layout. No list (hidden, or none in
    // the layout) or no session where one is needed: the command is refused by
    // a thrown error: the handler answers InternalError, which the window shows
    // in the strip when a person ran the command (`<title> failed: the handler
    // of <command> threw: Error: <reason>`).
    readonly property var rowCommands: ["archive", "rename", "setCategory", "foldCategory", "unfoldCategory", "pinCategory"]

    // The command sessions.search: the window opens its palette on the
    // sessions (Main.qml, openSessionSearch); a refusal as the other commands
    // of the list give it, when no list can be searched.
    function searchSessions() {
        if (view.listForSearch() === null) {
            throw new Error("no list of sessions is shown: show the lists first");
        }
        view.sessionSearchRequested();
        return null;
    }

    function listCommand(name) {
        const list = view.listsHidden ? null : view.listOfKeyboard();
        if (list === null || list.panel === null || typeof list.panel.listCommand !== "function") {
            throw new Error("no list of sessions is shown: show the lists first");
        }
        if (view.rowCommands.includes(name) && view.listOfKeyboard(false) === null) {
            return null;
        }
        const holder = view.slotWithKeyboard();
        let session;
        if (holder !== null && holder !== list) {
            const shown = holder.shownPanel === null ? null : holder.shownPanel.session;
            session = shown ? {
                "agent": shown.agent,
                "id": shown.id
            } : null;
        }
        const refusal = list.panel.listCommand(name, session);
        if (refusal !== "") {
            throw new Error(refusal);
        }
        return null;
    }

    // The nearest stack of tabs above the leaf `instance` in `node`, as {path,
    // node, branch} (`branch` is the tab that holds the leaf); null when the
    // leaf is not in `node`, {found: true, stack: null} when it is but has no
    // stack above it. `path` is the child indices from the root to `node`.
    function stackAbove(node, instance, path) {
        if (node.kind === "leaf") {
            return node.instance === instance ? {
                found: true,
                stack: null
            } : null;
        }
        for (let i = 0; i < node.children.length; ++i) {
            const inner = view.stackAbove(node.children[i], instance, path.concat([i]));
            if (inner === null) {
                continue;
            }
            if (inner.stack === null && node.kind === "tabs") {
                return {
                    found: true,
                    stack: {
                        path: path,
                        node: node,
                        branch: i
                    }
                };
            }
            return inner;
        }
        return null;
    }

    // Shows the next (step 1) or previous (step -1) tab of the stack that holds
    // the panel the commands act on, and gives the panel on it the keyboard. At
    // the last tab the next one is the first (the previous one at the first is
    // the last), as the keys of a browser do; the tabs of hidden lists have no
    // button and are stepped over. Outside a stack, or with no other tab to
    // show, nothing happens.
    function stepTab(step) {
        const target = view.targetInstance();
        const found = target !== "" && view.tree !== null ? view.stackAbove(view.tree, target, []) : null;
        if (found === null || found.stack === null) {
            return;
        }
        const stack = found.stack;
        const count = stack.node.children.length;
        for (let n = 1; n < count; ++n) {
            const at = ((stack.branch + step * n) % count + count) % count;
            if (stack.node.children[at].hidden !== true) {
                view.tabStepped(stack.path, at);
                return;
            }
        }
    }

    // The layout commands (the manifest of the built-in plugin `shell`
    // declares them) act on the panel that has the keyboard, else on the one
    // that had it last; a panel menu does not go through them but names its
    // panel. `Roost.commands` is null in a window that has no API.
    Component.onCompleted: {
        if (Roost.commands === null) {
            return;
        }
        const actions = {
            // Declared by the manifest of the plugin `chat`.
            "chat.open": "openChat",
            "layout.intoTabs": "intoTabs",
            "layout.outOfTabs": "outOfTabs",
            "layout.moveLeft": "moveLeft",
            "layout.moveRight": "moveRight",
            "layout.moveUp": "moveUp",
            "layout.moveDown": "moveDown",
            "layout.rotate": "rotate",
            "layout.swap": "swap",
            "layout.tabLeft": "tabLeft",
            "layout.tabRight": "tabRight",
            "layout.close": "close",
            "layout.toggleLists": "toggleLists",
            "layout.editLinks": "editLinks",
            "layout.undo": "undo",
            "layout.redo": "redo"
        };
        for (const id of Object.keys(actions)) {
            Roost.commands.registerCommand(id, view.guarded(args => view.edit(actions[id], args ?? {}, "")));
        }
        // The focus commands move the keyboard, they edit nothing; a popup that
        // is open keeps it (`guarded`).
        Roost.commands.registerCommand("layout.focusLeft", view.guarded(() => view.focusDirection(-1, 0)));
        Roost.commands.registerCommand("layout.focusRight", view.guarded(() => view.focusDirection(1, 0)));
        Roost.commands.registerCommand("layout.focusUp", view.guarded(() => view.focusDirection(0, -1)));
        Roost.commands.registerCommand("layout.focusDown", view.guarded(() => view.focusDirection(0, 1)));
        Roost.commands.registerCommand("layout.focusNext", view.guarded(() => view.focusStep(1)));
        Roost.commands.registerCommand("layout.focusPrevious", view.guarded(() => view.focusStep(-1)));
        // Choosing a tab is no edit of the layout (nothing to undo): the stack
        // takes the tab as it takes a click.
        Roost.commands.registerCommand("layout.nextTab", view.guarded(() => view.stepTab(1)));
        Roost.commands.registerCommand("layout.previousTab", view.guarded(() => view.stepTab(-1)));
        // The reset asks nothing: the old layout is in the history, `layout.undo`
        // brings it back.
        Roost.commands.registerCommand("layout.reset", view.guarded(() => view.edit("reset", {}, "")));
        // sessions.newSession is declared by the manifest of the plugin
        // `sessions`; the window runs it, as it runs the layout commands, because
        // the list it names depends on the links of the panel that has the keyboard.
        Roost.commands.registerCommand("sessions.newSession", () => view.newSession());
        // The rest of the commands of the list, the same way.
        for (const name of ["next", "previous", "nextTab", "nextSort", "toggleArchive", "toggleCompact", "help", "narrower", "wider", "pinCategory", "foldCategory", "unfoldCategory", "unfoldAll", "setCategory", "rename", "archive", "toggleFavorite", "nextWaiting"]) {
            Roost.commands.registerCommand("sessions." + name, () => view.listCommand(name));
        }
        // chat.quote is declared by the plugin `chat`, which has no backend,
        // and only a chat panel acts on it. With no chat panel (the chat is
        // off, or the layout has none) or one that does not have the keyboard
        // the key and the menu do nothing: roostd would answer that the
        // plugin has no backend. A chat panel with the keyboard is asked first.
        Roost.commands.registerCommand("chat.quote", () => null);
        // chat.toggleView, the same plugin: the window runs it, as the layout
        // commands, because the slot it acts on is the window's.
        Roost.commands.registerCommand("chat.toggleView", view.guarded(() => view.toggleChatView()));
        for (const card of ["model", "effort", "context", "usage"]) {
            Roost.commands.registerCommand("chat." + card, view.guarded(() => view.openChatCard(card)));
        }
        // The search of the sessions is the palette of the window: it opens on
        // the sessions of the list the keyboard is in.
        Roost.commands.registerCommand("sessions.search", () => view.searchSessions());
        view.registerAgentFallbacks();
    }

    Connections {
        target: Roost

        function onPluginsChanged() {
            view.registerAgentFallbacks();
        }

        // The answer of plugins.list can come inside the hello, before the
        // window says it is connected: pluginsChanged then finds the window
        // not connected, and no other comes.
        function onConnectedChanged() {
            view.registerAgentFallbacks();
        }
    }

    // The commands over a session of an agent (`<agent>.stop`, `.remove`,
    // `.respawn`, `.respawnAll`) without args act where a terminal or a list
    // takes them. Where none does (the keyboard is in the bottom area, the
    // layout has no terminal and no list, the lists are hidden) nothing
    // happens: the key must not go to roostd, which would say that the command
    // takes a session. This handler is the last resort. A panel that can act
    // has the keyboard, and CommandService asks the one with the keyboard
    // first (the one that had it last when none has it), so a handler that
    // acts is never behind this one; a run with args (the list's own after its
    // dialog, a palette's with a session) is declined and goes on to roostd.
    // Registered once for each command that an agent offers, and again when
    // the plugins change and when the window connects; nothing to unregister.
    property var fallbackCommandIds: ({})

    readonly property var fallbackVerbs: ["stop", "remove", "respawn", "respawnAll"]

    function registerAgentFallbacks() {
        if (Roost.commands === null || !Roost.connected) {
            return;
        }
        Roost.call("plugins.list", {}, (error, result) => {
            if (error) {
                console.info("shell: cannot list the agents: " + (error.message ?? error));
                return;
            }
            for (const entry of Roost.agentCommandIds(result, view.fallbackVerbs)) {
                if (!view.fallbackCommandIds[entry.id]) {
                    view.fallbackCommandIds[entry.id] = true;
                    Roost.commands.registerCommand(entry.id, args => (args !== undefined && args !== null) ? Roost.commands.decline : null);
                }
            }
        });
    }

    // The hidden lists, collapsed: the button that shows them is all it has.
    Item {
        id: listsStrip

        objectName: "listsStrip"
        visible: view.listsHidden
        width: view.stripWidth
        anchors.top: parent.top
        anchors.bottom: parent.bottom
        anchors.left: view.stripAtEnd ? undefined : parent.left
        anchors.right: view.stripAtEnd ? parent.right : undefined
        Accessible.role: Accessible.Pane
        Accessible.name: "Hidden session lists"

        ListsToggle {
            id: stripButton

            objectName: "listsStripButton"
            listsShown: false
            anchors.horizontalCenter: parent.horizontalCenter
            // The middle of the 76 high head of a list (the button is 34 high).
            y: 38 - height / 2
        }
    }

    LayoutNode {
        id: rootNode

        anchors.fill: parent
        anchors.leftMargin: view.stripAtEnd ? 0 : view.stripRoom
        anchors.rightMargin: view.stripAtEnd ? view.stripRoom : 0
        node: view.tree
        view: view
        path: []
    }

    // The panel that waits for the keyboard takes it when the last popup that
    // took the keyboard has closed: a popup leaves the overlay when it is
    // hidden (popupOpen).
    Connections {
        id: pendingKeyboard

        target: view.Overlay.overlay
        enabled: view.pendingFocus !== ""

        function onChildrenChanged() {
            Qt.callLater(view.applyPendingFocus);
        }
    }

    PanelMenu {
        id: panelMenu

        view: view
        panelTypes: view.panelTypes
        panelTitles: view.panelTypeTitles
        experimentalPanelTypes: view.experimentalPanelTypes
    }

    // The menu under the Split button of a header: the same items as the
    // submenu of the panel menu, on the panel of the header. Its items are named
    // apart (`splitMenuItem_`), the two menus have the same types.
    SplitWithMenu {
        id: splitMenu

        // The panel it is open on and where the keyboard goes back to.
        property string instance
        property string keep

        objectName: "splitMenu"
        // The binding to the button of the header goes with the menu: a
        // rebuild of the layout destroys the button.
        onClosed: splitMenu.x = 0
        itemPrefix: "splitMenuItem_"
        panelTypes: view.panelTypes
        panelTitles: view.panelTypeTitles
        experimentalPanelTypes: view.experimentalPanelTypes
        onPicked: (action, type) => view.edit(action, {
                panel: type,
                keepKeyboard: splitMenu.keep
            }, splitMenu.instance)
    }

    LinkEditor {
        id: linkEditor

        onClosed: Qt.callLater(view.applyPendingFocus)
        onLinkChosen: (instance, input, from, output, keepKeyboard) => view.layoutEdit("setLink", {
                instance: instance,
                input: input,
                from: from,
                output: output,
                keepKeyboard: keepKeyboard
            })
    }

    // Opens the menu of the panel of `slot` at the point (x, y) of the slot.
    function openMenu(slot, x, y) {
        panelMenu.openOn(slot, x, y);
    }

    // Opens it under the menu button of the header of `slot`; a second click on
    // the button closes the menu it opened.
    function openMenuUnder(slot, button) {
        if (view.headerMenuOpenFor(slot.instanceId)) {
            panelMenu.close();
            return;
        }
        panelMenu.openUnder(slot, button);
    }

    // Opens the Split with… menu under the Split button of the header of
    // `slot`, its right edge at the button's; a second click closes it.
    function openSplitUnder(slot, button) {
        if (splitMenu.visible && splitMenu.instance === slot.instanceId) {
            splitMenu.close();
            return;
        }
        splitMenu.instance = slot.instanceId;
        splitMenu.keep = view.keepKeyboardFor(slot);
        // A press on the button is not outside: its click closes the menu.
        splitMenu.closePolicy = Popup.CloseOnEscape | Popup.CloseOnPressOutsideParent;
        splitMenu.popup(button, button.width - splitMenu.implicitWidth, button.height);
        // The width of the rows is settled after the menu opens: the right
        // edge stays at the button's.
        splitMenu.x = Qt.binding(() => button.width - splitMenu.width);
    }

    // A menu that a header opened for the panel `instance` is open.
    function headerMenuOpenFor(instance) {
        return (panelMenu.visible && panelMenu.fromHeader && panelMenu.instance === instance) || (splitMenu.visible && splitMenu.instance === instance);
    }
}
