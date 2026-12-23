import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtCore
import Roost.Api
import RoostSessions

// The panel sessions.list: the sessions of all agents, grouped by category by
// SessionsList (module RoostSessions), which owns the rows, the cursor and the
// state kept in the store document `sessions`. Up and Down move the cursor
// over the stops: sessions and folded headers. Enter, or a tap on a row,
// writes the session under the cursor to `selected`, the output of the panel;
// Enter on a folded header unfolds it. Moving does not change `selected`:
// opening a session is not free. A tap on a header folds or unfolds it. The
// header of the layout shows the title (Sessions, or Archive), the button of
// the lists and the button "New session"; the head of the panel has the tabs
// with their counts.
//
// The keys of the list are commands (plugin.json of `sessions` and of `claude`,
// mostly `when: "sessions.list"`), so that the keymap table owns the keys, the
// palette and the Keys page show them, and keymap.json moves them; the
// commands with no default key are for the palette and keymap.json. The window
// runs the `sessions.*` ones (LayoutView.qml, listCommand, which calls the
// function of the same name here); this panel runs the commands of the agent
// (`<agent>.remove`, `.respawn`, `.respawnAll`: agentCommand) for a key of the
// list or the palette. The help overlay (the command `sessions.help`) reads the
// keys from the table. Only Enter and Esc are the panel's own keys. The
// command `sessions.search` is run by the window too (LayoutView.qml): it opens
// the command palette on the sessions, which is the search of the list (the list
// has no search field of its own). "New session" opens the form of a new
// session in place of the list: a task, a name and a category; its draft lives
// in the panel. The commands of the agent of the session (`<agent>.<verb>`,
// Roost.commands) that cannot be taken back (remove, respawn, respawn all and
// archive with a stop) ask in a modal dialog, and the footer shows the outcome
// as a notice. A start that the agent refuses because the directory is not
// trusted opens a dialog: "Trust in terminal" runs the same start in the
// terminal view, where the agent asks, and the new session is opened once it is
// listed.
FocusScope {
    id: root

    // A SessionRef, {agent, id}, or null; the output of the panel.
    property var selected: null

    // The narrowest the window may make the list: the width its rows and chips
    // are laid out for (the shell reads it, and `<` stops at it too). The
    // header of the layout counts its own width (the toggle, the title, the
    // sort button, "New session", the menu and the close) on top of this.
    readonly property real minimumWidth: 200

    // The lowest it may be: the chips whole with room below them, so that
    // they are never cut by the panel (#698). The header is not counted here.
    readonly property real minimumHeight: head.implicitHeight + 2 * Roost.theme.panelPadding

    // The header of the layout (PanelHeader.qml) shows these: the title, the
    // button that hides the lists before it (the arrow back to the list while
    // the form is open), and the sort button with "New session" at the right
    // end (not while the form is open). Both places count their width always,
    // so that the least width of the panel does not depend on the view.
    readonly property string panelTitle: root.newOpen ? "New session" : sessionsList.viewArchive ? "Archive" : "Sessions"

    // The order of a flat list, as the second line of the header says it; the
    // list by category says nothing, and nor does the form.
    readonly property string panelSubtitle: root.newOpen || sessionsList.sortMode === "category" ? "" : root.sortName

    // The widest of the titles in the font of the header, so that none is
    // elided at the least width and the least width does not depend on the view.
    readonly property real panelTitleMinimum: Math.max(titleSessions.advanceWidth, titleArchive.advanceWidth, titleNew.advanceWidth)

    TextMetrics {
        id: titleSessions

        font: Roost.theme.headingFont
        text: "Sessions"
    }

    TextMetrics {
        id: titleArchive

        font: Roost.theme.headingFont
        text: "Archive"
    }

    TextMetrics {
        id: titleNew

        font: Roost.theme.headingFont
        text: "New session"
    }

    property Item panelLeading: Item {
        implicitWidth: Math.max(listsToggle.implicitWidth, newBack.implicitWidth)
        implicitHeight: Math.max(listsToggle.implicitHeight, newBack.implicitHeight)

        ListsToggle {
            id: listsToggle

            objectName: "listsButton"
            anchors.centerIn: parent
            visible: !root.newOpen
        }

        // Cancel of the form, as Esc: the draft goes, the list has the keyboard.
        RoostIconButton {
            id: newBack

            objectName: "sessionsNewBack"
            anchors.centerIn: parent
            visible: root.newOpen
            implicitWidth: Roost.theme.controlHeight
            minHeight: Roost.theme.controlHeight
            focusPolicy: Qt.TabFocus
            tip: "Back to the list"
            KeyNavigation.tab: newTaskField
            KeyNavigation.backtab: newCreate
            Keys.onEscapePressed: root.closeNewForm()
            onClicked: root.closeNewForm()
            // Tabler Icons, icons/outline/arrow-left.svg (THIRD_PARTY_LICENSES).
            paths: '<path d="M5 12l14 0"/><path d="M5 12l6 6"/><path d="M5 12l6 -6"/>'
        }
    }

    // The name of the order of the list, for the name of the sort button.
    readonly property string sortName: sessionsList.sortMode === "waiting" ? "Waiting longest" : sessionsList.sortMode === "recent" ? "Recent activity" : "By category"

    // The sort button and `+`: both stay at the narrow header (the controls
    // are counted in its least width) and both go while the form is open.
    property Item panelControls: Item {
        implicitWidth: sortButton.implicitWidth + Roost.theme.spaceSmall + newButton.implicitWidth
        implicitHeight: Math.max(sortButton.implicitHeight, newButton.implicitHeight)

        // The same as `sessions.nextSort`: the next order, round.
        RoostIconButton {
            id: sortButton

            objectName: "sessionsSortButton"
            visible: !root.newOpen
            focusPolicy: Qt.NoFocus
            tip: "Sort"
            key: {
                Roost.keymapRevision;
                return Roost.keyOf("sessions.nextSort");
            }
            Accessible.name: "Sort: " + root.sortName
            // Tabler Icons, icons/outline/arrows-sort.svg (THIRD_PARTY_LICENSES).
            paths: '<path d="M3 9l4 -4l4 4m-4 -4v14"/><path d="M21 15l-4 4l-4 -4m4 4v-14"/>'
            onClicked: sessionsList.nextSort()
        }

        RoostIconButton {
            id: newButton

            objectName: "sessionsNewButton"
            x: sortButton.width + Roost.theme.spaceSmall
            visible: !root.newOpen
            variant: "primary"
            focusPolicy: Qt.NoFocus
            tip: "New session"
            key: {
                Roost.keymapRevision;
                return Roost.keyOf("sessions.newSession");
            }
            // Tabler Icons, icons/outline/plus.svg (THIRD_PARTY_LICENSES).
            paths: '<path d="M12 5l0 14"/><path d="M5 12l14 0"/>'
            onClicked: root.openNewForm()
        }
    }

    // The view of the list, for the titles of the window's menu items of
    // sessions.toggleCompact and sessions.toggleArchive (they say what the
    // item will do).
    readonly property bool compact: sessionsList.compact
    readonly property bool viewArchive: sessionsList.viewArchive

    // The id of this panel in the layout of the window, set by the window
    // before Component.onCompleted: the view of the list (query, tab, archive,
    // compact, the open session) is kept in the document `sessions` under it,
    // so that two lists in a window keep their own.
    property string instanceId: ""

    // Enter or a tap opened or targeted a row, the open one included: the shell
    // may move the keyboard to the terminal. Not emitted when Enter does
    // nothing.
    signal activated

    // `<` or `>`: the user asks the shell for a narrower (-1) or a wider (+1)
    // list. The shell decides the width; a shell without a handler does
    // nothing.
    signal widthStepRequested(int step)

    // The agent respawned a session that is open here (respawn, respawn all): the shell may
    // reopen it in the terminal once its old attach has ended. `session` is
    // {agent, id}.
    signal respawned(var session)

    // What `searchSessions` answers may have changed (a name, a state, a
    // category, the archive view, the sessions).
    signal searchChanged

    // The help overlay is open: it takes every key until Esc closes it (the
    // key of `sessions.help` closes it too). Opening it moves the keyboard to
    // the list, as search moves it to its field; closing it gives the keyboard
    // back to where it was (`helpKeyboardBefore`).
    property bool helpOpen: false
    property Item helpKeyboardBefore: null

    onHelpOpenChanged: {
        if (helpOpen) {
            loadHelpKeys();
            helpKeyboardBefore = root.Window.window ? root.Window.window.activeFocusItem : null;
            root.focusList();
            return;
        }
        const before = helpKeyboardBefore;
        helpKeyboardBefore = null;
        if (before !== null && before !== list && before.visible && before.enabled && !root.newOpen && root.promptKind === "") {
            before.forceActiveFocus();
        }
    }

    // The question of a command that cannot be taken back, while the dialog
    // asks: null or {action, ref, title, stop, agents, heading, text, button}.
    // `questionShown` is the last one, which the dialog keeps showing while it
    // closes.
    property var question: null
    property var questionShown: null

    // The footer. `notice` is the outcome of a command, cleared after
    // `noticeMs`. `noticeError` is the failure of a command: a line of its
    // own, which no outcome takes away and which stays until the next command
    // of the list or Esc on it.
    property string notice: ""
    property string noticeError: ""
    property int noticeMs: 8000

    // The prompt: "category" (the field of the footer) or "rename" (the field
    // in the title of the row of the session), or "" when there is none. The
    // session it is for is taken when the prompt opens (`promptRef`), whatever
    // the cursor and the polls do while the user types.
    property string promptKind: ""
    property var promptRef: null
    // The field takes a known category by its digit.
    readonly property bool promptPicksCategory: promptKind === "category"

    // The sessions deleted (d) whose rows have not left Roost.sessions yet:
    // they are forgotten by the list only when they have, or the list would
    // take the session that is still listed for a new one.
    property var forgetPending: []

    // The colours come from Roost.theme: the categories by the `colorIndex`
    // of the model.
    readonly property var categoryColors: Roost.theme.categories
    readonly property color textColor: Roost.theme.text
    readonly property var tabs: [
        {
            "name": "all",
            "label": "All"
        },
        {
            "name": "active",
            "label": "Active"
        },
        {
            "name": "unread",
            "label": "Unread"
        }
    ]

    // The text with its control characters (a newline, a tab, the line and
    // paragraph separators) as spaces: a label shows each of them as a break
    // or a gap, and the row of a list is one line.
    function oneLine(text) {
        return String(text).replace(/[\u0000-\u001f\u007f-\u009f\u2028\u2029]/g, " ");
    }

    // The words of the second line: a session that waits for the user says so.
    function stateWord(state) {
        return state === "blocked" || state === "needs_input" ? "waiting" : state;
    }

    // The clock of the waiting time in the rows (ms since the epoch): it moves
    // once a minute, so the text changes then and not per frame. Tests stop
    // `sessionsMinuteTimer` and write it.
    property double nowMs: Date.now()

    Timer {
        objectName: "sessionsMinuteTimer"
        interval: 60000
        repeat: true
        running: true
        onTriggered: root.nowMs = Date.now()
    }

    // The words of the second line of a session row: for a waiting one how long
    // it has waited (`waiting 12 min`), else the state word.
    function detailWord(session) {
        if (session.state !== "blocked" && session.state !== "needs_input") {
            return session.state;
        }
        return sessionsList.waitingText(session.waitingSince || 0, nowMs);
    }

    // Between the start of a reset of Roost.sessions and the reconcile of
    // `selected`: the list is not settled, so Enter does nothing.
    property bool resetting: false
    // The open session of the stored document was taken into `selected`, or
    // there was none: from now on `selected` is written to the document.
    property bool restored: false

    function isSame(a, b) {
        return a !== null && b !== null && a.agent === b.agent && a.id === b.id;
    }

    // Whether Roost.sessions lists the session, whatever the view shows: the
    // roles of Roost.sessions are the fields of sessions.list in this order
    // from Qt.UserRole: agent, id.
    function listed(ref) {
        if (!ref) {
            return false;
        }
        const count = Roost.sessions.rowCount();
        for (let row = 0; row < count; ++row) {
            const at = Roost.sessions.index(row, 0);
            if (Roost.sessions.data(at, Qt.UserRole) === ref.agent && Roost.sessions.data(at, Qt.UserRole + 1) === ref.id) {
                return true;
            }
        }
        return false;
    }

    // The title the list shows for the session, read from the data of the
    // list, not from a row: the row is hidden by a folded category, the search
    // or the other tab or view. The title of the agent, or the id, if the list
    // does not know the session.
    function titleOf(ref) {
        const known = sessionsList.sessionOf(ref);
        if (known && known.title) {
            return known.title;
        }
        const data = sessionData(ref);
        return data && data.title ? data.title : ref.id;
    }

    // {title, cwd, state} of a session of Roost.sessions, or null; the roles
    // are the fields of sessions.list in order: agent, id, title, cwd, state.
    function sessionData(ref) {
        const count = Roost.sessions.rowCount();
        for (let row = 0; row < count; ++row) {
            const at = Roost.sessions.index(row, 0);
            if (Roost.sessions.data(at, Qt.UserRole) === ref.agent && Roost.sessions.data(at, Qt.UserRole + 1) === ref.id) {
                return {
                    "title": Roost.sessions.data(at, Qt.UserRole + 2),
                    "cwd": Roost.sessions.data(at, Qt.UserRole + 3),
                    "state": Roost.sessions.data(at, Qt.UserRole + 4)
                };
            }
        }
        return null;
    }

    // `selected` goes when its session is no longer listed; not while the list
    // of the connection is missing: the terminal opens the same session when
    // the connection is back.
    function dropGone() {
        if (Roost.sessions.loaded && selected !== null && !listed(selected) && !isPending(selected)) {
            selected = null;
        }
    }

    // The start that the agent refused for a directory it does not trust, while
    // the dialog asks (`trustAsk`) and while the terminal view runs it
    // (`trusting`).
    // `trustAsk` is null or {trust, category, name, task, cwd}: `trust` is the
    // data of the refusal ({agent, cwd, home, pending}), the rest is the draft
    // of the form.
    // `trusting` is null or {ref, cwds, known, acceptedAt, category, name}:
    // `ref` is the pending session, the id the agent gave the refused start,
    // which no list has; the new session is the one of the agent in a
    // directory of `cwds` whose id is not in `known` and which started at
    // `acceptedAt` (the time of the click, in milliseconds) or later. The pending ref is `selected` for a while,
    // and is never given to the list's store or to sessions.open.
    property var trustAsk: null
    // The last `trustAsk`, which the dialog keeps showing while it closes.
    property var trustShown: null
    property var trusting: null
    // How much earlier than the click a session may be stamped and still be
    // the one the click started: the agent may round `startedAt` down to the
    // second, and its clock is read apart from the window's.
    readonly property int trustStartSlackMs: 2000

    function isPending(ref) {
        return trusting !== null && isSame(ref, trusting.ref);
    }

    // The ids that Roost.sessions lists for the agent.
    function listedIds(agent) {
        const ids = [];
        const count = Roost.sessions.rowCount();
        for (let row = 0; row < count; ++row) {
            const at = Roost.sessions.index(row, 0);
            if (Roost.sessions.data(at, Qt.UserRole) === agent) {
                ids.push(Roost.sessions.data(at, Qt.UserRole + 1));
            }
        }
        return ids;
    }

    // The refusal comes to the dialog; the form waits behind it.
    function askTrust(ask) {
        trustAsk = ask;
        trustShown = ask;
        trustDialog.open();
    }

    // Cancel and Esc: the start is dropped and the draft stays where the user
    // typed it, the form with the keyboard on its task.
    function declineTrust() {
        const ask = trustAsk;
        trustAsk = null;
        if (ask === null) {
            return;
        }
        if (newOpen) {
            newTaskField.forceActiveFocus();
        }
    }

    // "Trust in terminal": the form ends, as after a start that worked, and
    // the terminal view opens the pending start, which runs the same command
    // in its directory. The terminal has the keyboard, as after Enter on a
    // session. Not through sessions.open: it wants a listed session.
    function acceptTrust() {
        const ask = trustAsk;
        trustAsk = null;
        if (ask === null) {
            return;
        }
        closeNewForm(false);
        const agent = ask.trust.agent;
        trusting = {
            "ref": {
                "agent": agent,
                "id": ask.trust.pending
            },
            "cwds": [ask.trust.cwd, ask.cwd],
            "known": listedIds(agent),
            "acceptedAt": Date.now(),
            "category": ask.category,
            "name": ask.name
        };
        selected = trusting.ref;
        activated();
        checkTrusted();
    }

    // The session the trusted start made, once it is listed: of the agent, in
    // one of the directories, not listed when the dialog was answered and
    // started no earlier than then (`startedAt`, in milliseconds, as
    // Date.now()). The second test is what holds when the list was not loaded
    // at the click, so that `known` is empty: a session that was already
    // there is older. With several, the one started last. It becomes `selected`, with the category
    // and the name of the draft, as a start that worked.
    function checkTrusted() {
        if (trusting === null) {
            return;
        }
        const agent = trusting.ref.agent;
        let best = -1;
        let bestStarted = 0;
        const count = Roost.sessions.rowCount();
        for (let row = 0; row < count; ++row) {
            const at = Roost.sessions.index(row, 0);
            if (Roost.sessions.data(at, Qt.UserRole) !== agent || trusting.known.indexOf(Roost.sessions.data(at, Qt.UserRole + 1)) >= 0 || trusting.cwds.indexOf(Roost.sessions.data(at, Qt.UserRole + 3)) < 0) {
                continue;
            }
            const started = Roost.sessions.data(at, Qt.UserRole + 5) ?? 0;
            if (started < trusting.acceptedAt - trustStartSlackMs) {
                continue;
            }
            if (best < 0 || started > bestStarted) {
                best = row;
                bestStarted = started;
            }
        }
        if (best < 0) {
            return;
        }
        const at = Roost.sessions.index(best, 0);
        const ref = {
            "agent": agent,
            "id": Roost.sessions.data(at, Qt.UserRole + 1)
        };
        const title = Roost.sessions.data(at, Qt.UserRole + 2) || ref.id;
        const draft = trusting;
        trusting = null;
        if (draft.category !== "") {
            sessionsList.setCategory(ref, draft.category);
        }
        if (draft.name) {
            sessionsList.rename(ref, draft.name);
        }
        selected = ref;
        showNotice("\"" + title + "\" started");
    }

    // Once the document was read and the first list is in: the session that was
    // open when the window closed is selected again, if it is still listed;
    // `selected` never takes a session that is not. Then the document follows
    // `selected`, whatever it is, so that a session that is gone is not kept
    // as the open one.
    function restoreOpened() {
        if (restored || !sessionsList.ready || !Roost.sessions.loaded) {
            return;
        }
        restored = true;
        // The list has no search field: a query that an older window stored
        // would hide rows with no way to see why.
        if (sessionsList.query !== "") {
            sessionsList.query = "";
        }
        const ref = sessionsList.opened;
        if (ref !== null && selected === null && listed(ref)) {
            selected = ref;
        }
        if (!isSame(selected, ref)) {
            sessionsList.opened = isPending(selected) ? null : selected;
        }
    }

    // Enter: the session under the cursor becomes `selected`, unless it is
    // already, so that a session that is open is not opened again; a folded
    // header unfolds and opens nothing. Not while the list is being replaced:
    // the cursor is then not the user's.
    function openCurrent() {
        if (resetting || helpOpen) {
            return;
        }
        const ref = sessionsList.cursorSession;
        if (ref === null) {
            const category = sessionsList.cursorCategory;
            if (category !== null) {
                sessionsList.toggleFold(category);
            }
            return;
        }
        dismissError();
        if (!isSame(selected, ref)) {
            selected = ref;
        }
        activated();
    }

    // The command sessions.open {agent, id}, which the window runs when a
    // desktop notification is clicked: the session becomes `selected` and is
    // activated, as Enter on its row does, with the same guards: a question is
    // cancelled and nothing is opened; nothing while the list is replaced or
    // the help is open. A session that is not listed is a warning and nothing
    // else.
    function openSession(args) {
        if (question !== null) {
            dropQuestion();
            return;
        }
        if (resetting || helpOpen) {
            return;
        }
        const ref = {
            "agent": args?.agent ?? "",
            "id": args?.id ?? ""
        };
        if (!listed(ref)) {
            console.warn("sessions.open: no session " + ref.agent + "/" + ref.id);
            return;
        }
        if (!isSame(selected, ref)) {
            selected = ref;
        }
        activated();
    }

    // The command sessions.nextWaiting: opens the session that has waited
    // longest, as Enter on its row does; the key again goes to the next one
    // that waits, round the queue. With none waiting, or the open one alone,
    // a notice and nothing moves.
    function openOldestWaiting() {
        const oldest = sessionsList.oldestWaiting(selected);
        if (oldest === null) {
            showNotice("No session is waiting for you");
        } else if (isSame(selected, oldest)) {
            showNotice("No other session is waiting for you");
        } else {
            openSession(oldest);
        }
    }

    // The sessions of this list that have every word of `text` (as the search
    // of the list does), for the palette of the window: [{agent, id, title,
    // cwd, state}] as a row of the list shows them (the name the user gave,
    // else the agent's; the state word, `waiting` without the time; one line
    // each),
    // in the order of the list's source, of the archive view the list is in.
    // The palette opens one through `openSession`.
    function searchSessions(text) {
        return sessionsList.search(text).map(found => ({
                    "agent": found.agent,
                    "id": found.id,
                    "title": oneLine(found.title),
                    "cwd": oneLine(found.cwd),
                    "state": stateWord(found.state)
                }));
    }

    // The ListView follows the cursor of the model, whatever it did itself; its
    // highlight keeps the row in view.
    function syncCursor() {
        if (list.currentIndex !== sessionsList.cursorRow) {
            list.currentIndex = sessionsList.cursorRow;
        }
    }

    // The category of the session `ref`, "" for none, null when the session is
    // not in the list. Read from the data of the list, not from a row: the row
    // of a session of the terminal may be hidden.
    function categoryOf(ref) {
        const known = sessionsList.sessionOf(ref);
        return known ? known.category : null;
    }

    // Fold, unfold and pin act on the category of the cursor: of the session
    // under it, or of the folded header it is on; with `ref`, a session of
    // another panel (the terminal that shows it), on its category. "" is the
    // uncategorized, so the absence of a category is null, not falsy.
    function foldCursorCategory(ref, folded) {
        const category = ref ? categoryOf(ref) : sessionsList.cursorCategory;
        if (category !== null) {
            sessionsList.setFolded(category, folded);
        }
    }

    function pinCursorCategory(ref) {
        const category = ref ? categoryOf(ref) : sessionsList.cursorCategory;
        if (category !== null) {
            sessionsList.togglePin(category);
        }
    }

    // A tap on a header folds or unfolds its category and puts the cursor on
    // it, when it is a stop: a folded header is one, an unfolded one is not.
    // Nothing is opened and `selected` stays.
    function tapHeader(row, category, folded) {
        if (folded) {
            sessionsList.setCursorRow(row);
            sessionsList.toggleFold(category);
        } else {
            sessionsList.toggleFold(category);
            sessionsList.setCursorRow(row);
        }
        syncCursor();
        root.focusList();
    }

    // Dragging a session card to another category. The state is the panel's,
    // not a delegate's: the view makes and drops delegates while it scrolls
    // and while the list is replaced, and the drag must outlive the row it
    // began on. `dragRef` is the {agent, id} of the dragged session, null
    // without a drag. `dragPoint` is the pointer in the coordinates of the
    // list; `dropCategory` the category under it that takes the session (""
    // is Uncategorized), null where nothing is taken: the own category of the
    // session, a gap outside the rows, outside the list.
    property var dragRef: null
    property string dragTitle: ""
    property string dragDetail: ""
    property string dragAgent: ""
    property string dragCategory: ""
    property point dragPoint: Qt.point(0, 0)
    property size dragSize: Qt.size(0, 0)
    property var dropCategory: null
    property bool dropFolded: false

    // The row of the list under the point of the list's view; the gap between
    // two rows belongs to the row below it.
    function rowAt(point) {
        if (point.x < 0 || point.y < 0 || point.x > list.width || point.y > list.height) {
            return null;
        }
        const x = point.x + list.contentX;
        const y = point.y + list.contentY;
        return list.itemAt(x, y) ?? list.itemAt(x, y + Roost.theme.rowGap);
    }

    // What takes the dragged session at the pointer, for the highlight and
    // for the drop. The category of the session is read again each time: it
    // may have been changed from outside during the drag (a command, another
    // window), and then the new one is not a target. A session that is gone
    // keeps the last category it was seen in; the drop says it is gone.
    function updateDrop() {
        const item = dragRef === null ? null : rowAt(dragPoint);
        const own = dragRef === null ? null : categoryOf(dragRef);
        if (own !== null) {
            dragCategory = own;
        }
        if (item === null || item.model.category === dragCategory) {
            dropCategory = null;
            dropFolded = false;
            return;
        }
        dropCategory = item.model.category;
        dropFolded = item.isHeader && item.model.folded;
    }

    function clearDrag() {
        dragRef = null;
        dropCategory = null;
        dropFolded = false;
    }

    // Whether a press at the point of the list's view may start a drag: on a
    // session row, and not while the list is being replaced. A press on a
    // header or in a gap is left to the view (it scrolls).
    function dragStartsAt(press) {
        if (resetting) {
            return false;
        }
        const item = rowAt(press);
        return item !== null && !item.isHeader;
    }

    // The pointer went past the drag threshold on the list: the session row
    // under the press starts a drag. `press` is where the button went down,
    // `point` where the pointer is now (the drag is a few pixels old, and a
    // quick move may have gone far). The list takes the keyboard, as a tap on
    // a row does (Esc cancels).
    function beginDrag(press, point) {
        clearDrag();
        if (!dragStartsAt(press)) {
            return;
        }
        const item = rowAt(press);
        dragRef = {
            "agent": item.model.agent,
            "id": item.model.id
        };
        dragTitle = oneLine(item.model.title);
        const dragCwd = sessionsList.shortPath(oneLine(item.model.cwd));
        dragDetail = oneLine(detailWord(item.model)) + (dragCwd === "" ? "" : " · " + dragCwd);
        dragAgent = item.model.agent;
        dragCategory = item.model.category;
        dragSize = Qt.size(item.width, item.height);
        dragPoint = point;
        root.focusList();
        updateDrop();
    }

    function moveDrag(point) {
        if (dragRef !== null) {
            dragPoint = point;
            updateDrop();
        }
    }

    // The button is up: the session goes to the category under the pointer,
    // through the write of `sessions.setCategory`. A drag that was cut short
    // (Esc, the grab lost, the window deactivated) is `clearDrag`, not this:
    // it writes nothing. A list that is being replaced and a session that is
    // gone take nothing, and say so: the drop is refused, not lost.
    function endDrag() {
        if (dragRef === null) {
            return;
        }
        updateDrop();
        const ref = dragRef;
        const title = dragTitle;
        const target = dropCategory;
        const folded = dropFolded;
        clearDrag();
        if (target === null) {
            return;
        }
        if (resetting) {
            showError("The list is updating: \"" + title + "\" was not moved");
            return;
        }
        if (!listed(ref)) {
            showError("\"" + title + "\" is gone: it was not moved");
            return;
        }
        sessionsList.setCategory(ref, target);
        showNotice("\"" + title + "\" moved to " + (target === "" ? "Uncategorized" : oneLine(target)) + (folded ? " (folded)" : ""));
    }

    // Near the top or the bottom edge of the list it scrolls, faster the
    // closer the pointer is to the edge or past it.
    function scrollForDrag() {
        const edge = Roost.theme.rowHeight;
        const y = dragPoint.y;
        let step = 0;
        if (y < edge) {
            step = -Math.ceil(Math.min(1, (edge - y) / edge) * 12);
        } else if (y > list.height - edge) {
            step = Math.ceil(Math.min(1, (y - (list.height - edge)) / edge) * 12);
        }
        if (step === 0) {
            return;
        }
        const top = list.originY;
        const bottom = Math.max(top, list.originY + list.contentHeight - list.height);
        list.contentY = Math.max(top, Math.min(bottom, list.contentY + step));
        updateDrop();
    }

    // The form of a new session ("New session"), shown in place of the list. Its
    // draft is kept here, in the panel, while the form is open, whatever
    // takes the keyboard: Cancel, Esc and Create end it.
    property bool newOpen: false
    // The task, the first message to the agent; the name is optional.
    property string draftTask: ""
    property string draftName: ""
    // The category of the draft: a known one, "" for none, or a new one typed
    // in `draftNewName` when `draftNewCategory` is set.
    property string draftCategory: ""
    property bool draftNewCategory: false
    property string draftNewName: ""
    // The directory of the session as typed (`~` allowed), prefilled with the
    // default of the cursor; checked when Create is pressed.
    property string draftDirectory: ""
    // The favorite directory the arrows picked into the field (an index into
    // `sessionsList.favorites`), -1 when the text was typed. `favoriteExists`
    // is {path: exists}, the answer of `probeDirectories`: a favorite that is
    // `false` there is greyed and cannot be picked; one not answered yet is
    // taken as existing.
    property int favoriteAt: -1
    property var favoriteExists: ({})
    // Tab in the field: the directories that complete the typed component,
    // shown under the field after the second Tab, and the text for which
    // several matched with nothing to add (the next Tab lists them).
    property var dirCandidates: []
    property bool dirCandidatesTruncated: false
    property string dirAmbiguous: ""
    // The suggestions under the field while the user types: the full text of
    // each matching directory (with the trailing slash), how many Tab
    // answers are still to come, and whether Esc closed the list (until the
    // next edit of the text).
    property var suggestions: []
    property int tabPending: 0
    property bool suggestClosed: false
    // The agent of the session under the cursor when the form opens: the default of `draftAgent`. The directory of the cursor goes
    // to `draftDirectory`.
    property var draftTarget: null
    // The agent the form starts the session with: the one of the cursor if it
    // can start sessions, else the one chosen last in a form (kept in the
    // view), else the first. `newAgents` are the agents that have a
    // `newSession` command, in the order of the plugins, once `newAgentsLoaded`
    // (an answer of the list, empty or not); `newAgentsProblem` is why the list
    // of the plugins failed: Create is off until a new question gets an answer.
    // `newAgentsAsked` numbers the question, as `newStart` numbers a start.
    property string draftAgent: ""
    property var newAgents: []
    property bool newAgentsLoaded: false
    property string newAgentsProblem: ""
    property int newAgentsAsked: 0
    // The start of the form: while it runs Create does nothing; a failure
    // leaves the form with its draft and `newProblem` says why. `newStart`
    // numbers the start: a Cancel ends the form's claim on it (a late answer
    // is not the form's any more).
    property bool newStarting: false
    property string newProblem: ""
    property int newStart: 0

    // Why the agent of the form cannot start: the reason its list gave, or "".
    // It is shown in place of the reason of a failed start, and Create is off.
    readonly property string agentProblem: {
        const reason = unavailableReason(draftAgent);
        return reason === "" ? "" : draftAgent + " is unavailable: " + reason;
    }

    // Create goes off while it has the keyboard, and a disabled button drops
    // it: the agent row, whose choice caused it, takes it, so that Esc and Tab
    // still work in the form.
    onAgentProblemChanged: {
        if (newOpen && agentProblem !== "" && newCreate.activeFocus) {
            newAgentBox.forceActiveFocus();
        }
    }

    // The agent list of the form: the id of the agent, marked when its adapter
    // did not answer with a list.
    readonly property var agentChoices: newAgents.map(agent => unavailableReason(agent) === "" ? agent : agent + " (unavailable)")

    // The index of `draftAgent` in the row of the form. A new model resets the
    // index of a ComboBox to 0, and `agentChoices` changes with every reason of
    // an agent that cannot list. A binding of `currentIndex` that calls this
    // reads `agentChoices` itself (a property of its own would not notify when
    // its value stays), so it runs again after each such change.
    function draftAgentIndex() {
        return agentChoices.length < 0 ? -1 : newAgents.indexOf(draftAgent);
    }

    // The reason an agent's list failed (Roost.sessions.unavailable), or "".
    function unavailableReason(agent) {
        for (const entry of Roost.sessions.unavailable) {
            if (entry.agent === agent) {
                return entry.reason === "" ? "no answer" : entry.reason;
            }
        }
        return "";
    }

    // The entries of the category list of the form: none, the known ones, a
    // new one. The category of the draft stays among them while the form holds
    // it, even when no session has it any more (the list was replaced, or its
    // last session left): the box shows what Create applies.
    readonly property var categoryChoices: {
        const known = sessionsList.knownCategories;
        const kept = draftCategory !== "" && !draftNewCategory && known.indexOf(draftCategory) < 0 ? [draftCategory] : [];
        return ["Uncategorized"].concat(known, kept, ["New category…"]);
    }

    // The permission modes the form offers per agent, in the order of the Mode
    // list: `id` is what the document remembers, `flags` go to the agent's
    // `newSession` after its own `--bg`. The first mode is the agent's own
    // default: no flags, so its settings apply. An agent that is not here has
    // no modes, and the form shows no Mode choice for it.
    readonly property var agentModes: ({
            "claude": [
                {
                    "id": "default",
                    "title": "Default",
                    "flags": []
                },
                {
                    "id": "plan",
                    "title": "Plan",
                    "flags": ["--permission-mode", "plan"]
                },
                {
                    "id": "acceptEdits",
                    "title": "Accept edits",
                    "flags": ["--permission-mode", "acceptEdits"]
                },
                {
                    "id": "auto",
                    "title": "Auto",
                    "flags": ["--permission-mode", "auto"]
                }
            ]
        })

    // The modes of the agent: [] for an agent that has none.
    function modesOf(agent) {
        return agentModes[agent] ?? [];
    }

    // The index of the mode the form shows for the agent: the one remembered
    // in the document (`sessionsList.newModes`), the first when none or one
    // that is not offered any more. A binding that calls this reads
    // `newModes` itself, so it runs again when a mode is chosen.
    function modeIndex(agent) {
        const modes = modesOf(agent);
        const chosen = sessionsList.newModes[agent];
        const index = modes.findIndex(mode => mode.id === chosen);
        return index < 0 ? 0 : index;
    }

    // The flags that start the agent in the mode the form shows: none for an
    // agent without modes and for its first mode.
    function modeFlags(agent) {
        const modes = modesOf(agent);
        return modes.length === 0 ? [] : modes[modeIndex(agent)].flags;
    }

    function openNewForm() {
        if (!newOpen) {
            // A question or a prompt of the list is dropped, not left for the
            // list that is hidden: the prompt would hand the keyboard to it
            // when the task takes it.
            dropQuestion();
            resetPrompt();
            const base = newSessionBase();
            draftTask = "";
            draftName = "";
            draftCategory = base.category;
            draftNewCategory = false;
            draftNewName = "";
            draftDirectory = sessionsList.shownDirectory(base.cwd);
            favoriteAt = -1;
            dirCandidates = [];
            dirCandidatesTruncated = false;
            dirAmbiguous = "";
            suggestions = [];
            suggestClosed = false;
            tabPending = 0;
            sessionsList.probeDirectories(sessionsList.favorites);
            draftTarget = {
                "agent": base.agent
            };
            draftAgent = "";
            newAgents = [];
            newAgentsLoaded = false;
            newAgentsProblem = "";
            newStarting = false;
            newProblem = "";
            newOpen = true;
            askNewAgents();
        }
        newTaskField.forceActiveFocus();
    }

    // The agents the form offers: those with a `newSession` command. The agent
    // of the draft is the default of the form once they are known. The list
    // is asked again only while it has not come (a failed answer): nothing is
    // chosen before it comes.
    function askNewAgents() {
        const asked = ++newAgentsAsked;
        agentsWithCommand("newSession", agents => {
            if (asked !== newAgentsAsked) {
                return;
            }
            newAgents = Array.from(agents);
            draftAgent = defaultNewAgent(newAgents);
            newAgentsProblem = "";
            newAgentsLoaded = true;
        }, message => {
            // The list of plugins failed (roostd not connected yet, say): no
            // agent is offered, Create is off and the reason is shown. The
            // form asks again when roostd connects and when the row opens.
            if (asked === newAgentsAsked) {
                newAgents = [];
                newAgentsLoaded = false;
                newAgentsProblem = "No agent list: " + message;
            }
        });
    }

    function defaultNewAgent(agents) {
        const cursor = draftTarget === null ? "" : draftTarget.agent;
        if (agents.indexOf(cursor) >= 0) {
            return cursor;
        }
        const last = sessionsList.newAgent;
        return agents.indexOf(last) >= 0 ? last : (agents[0] ?? "");
    }

    // Cancel and Esc: the draft goes, the list has the keyboard. A start that
    // is still running goes on: a session it starts is listed, a failure of it
    // comes to the footer. `takeKeyboard` false (the answer of a start, which
    // comes whenever): the list is only the focus of its panel, the keyboard
    // stays where the user took it.
    function closeNewForm(takeKeyboard = true) {
        newOpen = false;
        newStarting = false;
        newStart++;
        newAgentsAsked++;
        draftTarget = null;
        if (takeKeyboard) {
            root.focusList();
        } else {
            list.focus = true;
        }
    }

    // The text of the Directory field is now `text`, with the cursor at its
    // end; what was picked or listed for the old text is dropped.
    function setDirectory(text) {
        draftDirectory = text;
        newDirectoryField.cursorPosition = text.length;
        newProblem = "";
        dirCandidates = [];
        dirCandidatesTruncated = false;
        dirAmbiguous = "";
        suggestions = [];
        suggestClosed = false;
        tabPending = 0;
    }

    // Up and Down in the field: the next (step 1) or previous (-1) favorite
    // that exists goes into the field; at the end of the list nothing moves.
    function pickFavorite(step) {
        const favorites = sessionsList.favorites;
        let at = favoriteAt < 0 && step < 0 ? favorites.length - 1 : favoriteAt + step;
        while (at >= 0 && at < favorites.length && favoriteExists[favorites[at]] === false) {
            at += step;
        }
        if (at >= 0 && at < favorites.length) {
            setDirectory(sessionsList.shownDirectory(favorites[at]));
            favoriteAt = at;
        }
    }

    // Tab in the field asks for the completion; `onDirectoryCompleted` acts on
    // the answer, which comes from another thread.
    function completeDirectory() {
        tabPending += 1;
        sessionsList.completeDirectory(draftDirectory);
    }

    // The answer for `typed`, if the field still holds it. One answer serves
    // every Tab that asked for this text (equal requests are one), so the Tab
    // logic runs once for each, as long as the field still has the text and
    // the keyboard.
    function directoryCompleted(typed, result) {
        if (!newOpen || typed !== draftDirectory || !newDirectoryField.activeFocus) {
            return;
        }
        if (tabPending === 0) {
            const base = typed.substring(0, typed.lastIndexOf("/") + 1);
            suggestions = result.candidates.slice(0, 8).map(name => base + name + "/");
            return;
        }
        while (tabPending > 0 && typed === draftDirectory && newDirectoryField.activeFocus) {
            tabPending -= 1;
            applyTabAnswer(typed, result);
        }
        tabPending = 0;
    }

    // What one Tab does with the answer. With nothing to add: the first Tab
    // does nothing, the second lists the candidates (as bash), the next one,
    // with the text still the same and the list shown, moves the keyboard to
    // Category; so does a Tab with no match at all or with the text naming the
    // only directory. An incomplete answer (`truncated`: the directory is too
    // big to be read whole) completes nothing and moves nothing: it lists what
    // was found.
    function applyTabAnswer(typed, result) {
        const names = result.candidates;
        const listed = dirCandidates.length > 0 || dirCandidatesTruncated;
        if (result.truncated) {
            if (listed) {
                newCategoryBox.forceActiveFocus(Qt.TabFocusReason);
            } else {
                dirCandidates = names;
                dirCandidatesTruncated = true;
            }
        } else if (result.text !== typed) {
            setDirectory(result.text);
            dirAmbiguous = names.length > 1 ? result.text : "";
            // The rows are of the old text: drop them and ask for the new one.
            suggestions = [];
            suggestTimer.restart();
        } else if (names.length === 0 || names.length === 1 || listed) {
            newCategoryBox.forceActiveFocus(Qt.TabFocusReason);
        } else if (dirAmbiguous === typed) {
            dirCandidates = names;
        } else {
            dirAmbiguous = typed;
        }
    }

    function canCreate() {
        return newAgentsLoaded && agentProblem === "" && draftTask.trim() !== "" && (!draftNewCategory || draftNewName.trim() !== "");
    }

    // Create: the session starts with the task as its first message. A name, when there is one, becomes its title; without one the
    // title stays the agent's. The form stays open until the agent answers:
    // then it closes, or, on a failure, it stays with the draft and the
    // reason. A second Create while the start runs does nothing. A directory
    // that cannot be entered (`checkDirectory`) starts nothing: the form stays
    // with the reason under Create.
    function createFromForm() {
        if (!newOpen || newStarting || !canCreate()) {
            return;
        }
        const directory = sessionsList.checkDirectory(draftDirectory);
        if (directory.problem !== "") {
            newProblem = directory.problem;
            revealNewProblem();
            return;
        }
        const agent = draftAgent;
        const task = draftTask.trim();
        const name = draftName.trim();
        const category = draftNewCategory ? draftNewName.trim() : draftCategory;
        const start = ++newStart;
        // The disabled button drops the keyboard: Esc needs it in the form.
        if (newCreate.activeFocus) {
            newTaskField.forceActiveFocus();
        }
        newStarting = true;
        newProblem = "";
        const flags = modeFlags(agent);
        startSession(agent, directory.path, task, category, name, (problem, trust) => {
            if (start !== newStart) {
                // Cancelled meanwhile: the form is not waiting for this.
                if (problem !== "") {
                    showError(problem);
                }
                return;
            }
            newStarting = false;
            if (trust !== null) {
                newProblem = "";
                askTrust({
                    "trust": trust,
                    "category": category,
                    "name": name,
                    "task": task,
                    "cwd": directory.path
                });
            } else if (problem === "") {
                // The keyboard moves only if the form has it: the user may
                // have gone to another panel while the agent started.
                closeNewForm(root.activeFocus);
            } else {
                newProblem = problem;
                revealNewProblem();
            }
        }, true, flags);
    }

    // The reason is under Create: Create from the keyboard moved the keyboard,
    // and the form's view, to the task at the top. The column places the shown
    // reason at its next polish: place it now, then scroll.
    function revealNewProblem() {
        Qt.callLater(() => {
            newFields.forceLayout();
            newScroll.reveal(newProblemLabel);
        });
    }

    // Opens the prompt of the footer with its text. The keys then go to the
    // text field, not to the list.
    function openPrompt(kind, ref, text) {
        promptKind = kind;
        promptRef = ref;
        promptInput.text = text;
        promptInput.cursorPosition = text.length;
        promptInput.forceActiveFocus();
    }

    // The title of the session is edited in its row: the field of the row
    // takes the keyboard when the row has it (`row.isRenaming`).
    function openRename(ref) {
        if (sessionsList.rowOf(ref) < 0 && !sessionsList.reveal(ref)) {
            return;
        }
        dismissError();
        // The ring and the buttons are on the row that has the field. First:
        // a move of the cursor under an open field takes its focus.
        sessionsList.setCursorRow(sessionsList.rowOf(ref));
        syncCursor();
        promptKind = "rename";
        promptRef = ref;
        list.positionViewAtIndex(sessionsList.rowOf(ref), ListView.Contain);
    }

    // The keyboard goes to the list. The field of a row is in the focus scope
    // of the list, which would hand the keyboard back to it: the edit ends first.
    function focusList() {
        if (promptKind === "rename") {
            cancelPrompt();
        } else {
            list.forceActiveFocus();
        }
    }

    // The prompt ends; the keyboard stays where it is.
    function resetPrompt() {
        promptKind = "";
        promptRef = null;
        promptInput.text = "";
    }

    function closePrompt() {
        resetPrompt();
        list.forceActiveFocus();
    }

    // Enter: the category or the name goes to the model.
    function submitPrompt(text) {
        const ref = promptRef;
        const kind = promptKind;
        closePrompt();
        if (kind === "category") {
            sessionsList.setCategory(ref, text.trim());
        } else if (kind === "rename") {
            sessionsList.rename(ref, text);
        }
    }

    // Esc: nothing changes.
    function cancelPrompt() {
        closePrompt();
    }

    // c: the prompt, e: the field of the row, for the session under the cursor, or for `target`
    // (the session of the terminal that asked); on a header there is no
    // session and nothing happens.
    function openSessionPrompt(kind, target) {
        const ref = target ?? sessionsList.cursorSession;
        if (ref === null) {
            return;
        }
        if (kind === "rename") {
            openRename(ref);
            return;
        }
        dismissError();
        openPrompt(kind, ref, (target ? categoryOf(ref) : sessionsList.cursorCategory) ?? "");
    }

    // The commands of the list, which the plugin `sessions` declares with the
    // keys of the list (design.md §16): `name` is the id without `sessions.`.
    // The window finds the list the command is for and calls this. `session`
    // is undefined for the cursor row (the keyboard is in the list), the
    // {agent, id} the terminal shows when the keyboard is in the terminal that
    // the list feeds, and null when that panel shows no session. Returns the
    // reason the command was refused, "" when it ran or had nothing to do (a
    // header under the cursor, a form or the help over the list: the key is
    // taken and does nothing, as it was before the keys were commands).
    function listCommand(name, session) {
        if (name === "help" && helpOpen) {
            // The help takes every key; the key of the command closes it.
            helpOpen = false;
            return "";
        }
        if (name === "toggleFavorite") {
            // Only the form has a directory: the key does nothing elsewhere.
            if (newOpen && !helpOpen) {
                newProblem = sessionsList.toggleFavorite(draftDirectory);
            }
            return "";
        }
        if (newOpen || helpOpen) {
            return "";
        }
        // A flat list has no categories on show: what acts on one does nothing,
        // as on a header (`sessions.setCategory` still works).
        if (["pinCategory", "foldCategory", "unfoldCategory", "unfoldAll"].includes(name) && sessionsList.sortMode !== "category") {
            return "";
        }
        const needsSession = ["pinCategory", "foldCategory", "unfoldCategory", "setCategory", "rename", "archive"].includes(name);
        if (needsSession && session === null) {
            return "the panel that has the keyboard shows no session";
        }
        switch (name) {
        case "next":
            sessionsList.move(1);
            break;
        case "previous":
            sessionsList.move(-1);
            break;
        case "nextTab":
            sessionsList.nextTab();
            break;
        case "nextSort":
            sessionsList.nextSort();
            break;
        case "toggleArchive":
            sessionsList.viewArchive = !sessionsList.viewArchive;
            break;
        case "toggleCompact":
            sessionsList.compact = !sessionsList.compact;
            break;
        case "help":
            helpOpen = true;
            break;
        case "narrower":
            widthStepRequested(-1);
            break;
        case "wider":
            widthStepRequested(1);
            break;
        case "pinCategory":
            pinCursorCategory(session);
            break;
        case "foldCategory":
            foldCursorCategory(session, true);
            break;
        case "unfoldCategory":
            foldCursorCategory(session, false);
            break;
        case "unfoldAll":
            sessionsList.unfoldAll();
            break;
        case "setCategory":
            openSessionPrompt("category", session);
            break;
        case "rename":
            openSessionPrompt("rename", session);
            break;
        case "archive":
            askArchive(session);
            break;
        case "nextWaiting":
            if (!sessionsList.ready || sessionsList.holding()) {
                return "the list is not loaded yet";
            }
            openOldestWaiting();
            break;
        default:
            return "the list has no command " + name;
        }
        return "";
    }

    // The answer of the plugin list comes later than the key: by then the
    // window may have moved to another question, the prompt, the form or the
    // help, and the dialog must not open over them.
    function canAsk() {
        return question === null && promptKind === "" && !newOpen && !helpOpen;
    }

    // The question comes to the dialog; the keyboard starts on Cancel.
    function askQuestion(asked) {
        question = asked;
        questionShown = asked;
        questionDialog.open();
    }

    // The question is dropped without an answer, by a command that takes the
    // window elsewhere.
    function dropQuestion() {
        question = null;
        if (questionDialog.visible) {
            questionDialog.close();
        }
    }

    // The outcome of a command: fades after `noticeMs`. Both kinds go to the
    // log, one line each, so that a faded one can be found there. The screen
    // reader hears it at each outcome, also one with the words of the one
    // before: the event is announced here, not the change of the label.
    function showNotice(text) {
        console.info("sessions: " + text);
        Accessible.announce(text, Accessible.Polite);
        notice = text;
        noticeTimer.restart();
    }

    // The failure of a command: stays until the next command that applies to
    // its row, or Esc. The outcome line is not touched (the outcome of another
    // command may be on it); only `waiting`, the line this command put there
    // while it ran ("Deleting…"), goes with it.
    function showError(text, waiting) {
        console.warn("sessions: " + text);
        Accessible.announce(text, Accessible.Assertive);
        if (waiting !== undefined && notice === waiting) {
            notice = "";
        }
        noticeError = text;
    }

    // The next command that applies to its row (a key that does nothing on a
    // header is none) and Esc take a failure away.
    function dismissError() {
        noticeError = "";
    }

    // The line under the list for a list that is not saved. A list that is
    // read-only (the read failed, or the document is of another version) keeps
    // its changes in the window only: the next read of the stored list
    // (SessionsList::restore: a reconnect to roostd, a change by another
    // writer) puts the document of the store over them. After a failed write
    // the next change writes again; a window that closes before loses it.
    function storeProblemText(problem, readOnly) {
        if (problem === "") {
            return "";
        }
        return readOnly ? "Changes to the list are not saved: " + problem + ". They are kept until the window closes or the stored list is read again." : "The last change to the list was not saved: " + problem + ". It is saved with the next change, or lost if the window closes before.";
    }

    // callback(error, result) of a command `<agent>.<verb>`.
    function runCommand(agent, verb, args, callback) {
        Roost.commands.run(agent + "." + verb, args, callback);
    }

    // The agent's commands the list answers (the manifest of the agent has
    // `<agent>.remove`, `.respawn`, `.respawnAll`; the first two have a key of
    // the window, the last is for the palette). The list takes them, whatever
    // started the run (the key of the window, the palette), when it has the
    // keyboard and the run has no `args`: it acts on the row under the cursor
    // and asks in the dialog of the list. Otherwise it declines, and the
    // command goes to the next registrant, then to roostd: without the
    // keyboard in the list (a terminal that has it answers for its own
    // session, TerminalPanel.qml), and with `args`, as the run of the list
    // itself after the answer of the dialog (it passes `{session}`, `{}` for
    // respawnAll). A form or the help over the list: the key is taken and
    // nothing is asked. Registered for every agent that offers the command,
    // and again when the plugins change; nothing to unregister.
    property var agentCommandIds: ({})

    readonly property var agentVerbs: ["remove", "respawn", "respawnAll"]

    function registerAgentCommands() {
        if (Roost.commands === null || !Roost.connected) {
            return;
        }
        Roost.call("plugins.list", {}, (error, result) => {
            if (error) {
                console.info("sessions: cannot list the agents: " + (error.message ?? error));
                return;
            }
            for (const entry of Roost.agentCommandIds(result, agentVerbs)) {
                if (!agentCommandIds[entry.id]) {
                    agentCommandIds[entry.id] = true;
                    Roost.commands.registerCommand(entry.id, args => agentCommand(entry.verb, args));
                }
            }
        });
    }

    function agentCommand(verb, args) {
        if ((args !== undefined && args !== null) || !activeFocus) {
            return Roost.commands.decline;
        }
        if (newOpen || helpOpen) {
            return null;
        }
        if (verb === "remove") {
            askForSession("delete", "remove", "Delete", deleteText);
        } else if (verb === "respawn") {
            askForSession("respawn", "respawn", "Respawn", respawnText);
        } else {
            askRespawnAll();
        }
        return null;
    }

    // The keys of the help, from the keymap table of roostd: for a command id
    // the keys of the table that are in the list's own `when` (and, for the
    // commands of the window, the ones without), in the order of the table. The
    // table is asked when the panel starts and every time the help opens.
    property var helpKeys: ({})

    function loadHelpKeys() {
        if (!Roost.connected) {
            return;
        }
        Roost.call("keymap.get", {}, (error, result) => {
            if (error) {
                console.info("sessions: cannot read the keys: " + (error.message ?? error));
                return;
            }
            const keys = {};
            for (const binding of result.bindings) {
                if (binding.args !== undefined && binding.args !== null) {
                    continue;
                }
                (keys[binding.command] = keys[binding.command] ?? []).push({
                    "key": binding.key,
                    "when": binding.when ?? ""
                });
            }
            helpKeys = keys;
        });
    }

    // The lines of the help by group: `commands` are the ids whose keys are
    // shown (`anyWhen`: the keys without a panel too, those of the window),
    // `extra` are keys that are no commands, `text` says what they do.
    readonly property var helpGroups: [
        {
            "title": "Move",
            "lines": [
                {
                    "commands": ["sessions.next", "sessions.previous"],
                    "text": "move the cursor"
                },
                {
                    "extra": ["Enter"],
                    "commands": [],
                    "text": "open the session, unfold a folded category"
                },
                {
                    "commands": ["sessions.nextWaiting"],
                    "anyWhen": true,
                    "text": "open the session waiting longest"
                }
            ]
        },
        {
            "title": "View",
            "lines": [
                {
                    "commands": ["sessions.nextTab"],
                    "text": "next tab (All, Active, Unread)"
                },
                {
                    "commands": ["sessions.nextSort"],
                    "text": "next order (by category, waiting longest, recent activity): the last two drop the category headers"
                },
                {
                    "commands": ["sessions.toggleArchive"],
                    "text": "sessions or archive"
                },
                {
                    "commands": ["sessions.toggleCompact"],
                    "text": "compact: the second line only under the cursor"
                },
                {
                    "commands": ["sessions.foldCategory"],
                    "text": "fold the category under the cursor"
                },
                {
                    "commands": ["sessions.unfoldCategory"],
                    "text": "unfold the category under the cursor"
                },
                {
                    "commands": ["sessions.unfoldAll"],
                    "text": "unfold all"
                },
                {
                    "commands": ["sessions.pinCategory"],
                    "text": "pin the category under the cursor"
                },
                {
                    "commands": ["sessions.search"],
                    "text": "search the sessions: opens the command palette"
                },
                {
                    "commands": ["sessions.setCategory"],
                    "text": "category of the session under the cursor (1-9 picks a known one, empty clears)"
                },
                {
                    "commands": ["sessions.rename"],
                    "text": "rename the session under the cursor (empty restores the agent's title)"
                }
            ]
        },
        {
            "title": "Sessions",
            "lines": [
                {
                    "commands": ["claude.remove"],
                    "anyWhen": true,
                    "text": "delete the session under the cursor (asks in a dialog)"
                },
                {
                    "commands": ["sessions.archive"],
                    "text": "archive it, and stop it if the agent can (asks only for the stop); in the archive: restore it"
                },
                {
                    "commands": ["claude.respawn"],
                    "anyWhen": true,
                    "text": "respawn it (asks in a dialog)"
                },
                {
                    "commands": ["claude.respawnAll"],
                    "text": "respawn all sessions (asks in a dialog)"
                },
                {
                    "commands": ["sessions.newSession"],
                    "anyWhen": true,
                    "text": "new session (the form)"
                }
            ]
        },
        {
            "title": "Window",
            "lines": [
                {
                    "commands": ["sessions.narrower"],
                    "text": "narrower list"
                },
                {
                    "commands": ["sessions.wider"],
                    "text": "wider list"
                },
                {
                    "commands": ["sessions.help"],
                    "text": "this help (Esc closes it)"
                },
                {
                    "commands": ["shell.focusList"],
                    "anyWhen": true,
                    "text": "from the terminal back to the list"
                }
            ]
        }
    ]

    // The text of one group of the help: a line is `keys   what they do`.
    function helpText(group) {
        const lines = [];
        for (const line of group.lines) {
            const keys = (line.extra ?? []).slice();
            for (const command of line.commands) {
                for (const entry of helpKeys[command] ?? []) {
                    if ((entry.when === "sessions.list" || (line.anyWhen === true && entry.when === "")) && !keys.includes(entry.key)) {
                        keys.push(entry.key);
                    }
                }
            }
            // A command with no key is for the palette (and keymap.json).
            const loaded = Object.keys(helpKeys).length > 0;
            lines.push((keys.length > 0 ? keys.join(" ") : loaded ? "palette" : "…") + "   " + line.text);
        }
        return group.title + "\n" + lines.join("\n");
    }

    // The code of the error of a command whose connection to roostd went away
    // before the answer (protocol::EErrorCode::ConnectionLost).
    readonly property int connectionLost: -32002

    function failure(error) {
        return error && error.message ? error.message : "roostd gave no reason; the log may have it";
    }

    // The session under the cursor as a plain {agent, id} of its own: what the
    // model returns is not kept stable when the edits that follow move the
    // cursor (x archives the session and the cursor leaves it).
    function cursorRef() {
        const ref = sessionsList.cursorSession;
        return ref === null ? null : {
            "agent": ref.agent,
            "id": ref.id
        };
    }

    // The text of the question of the removal of a session.
    readonly property string deleteText: "The agent is stopped and the session leaves the list. Roost cannot bring it back; the transcript stays on disk."

    // The text of the question of the respawn of a session.
    readonly property string respawnText: "The agent starts again with the same id and flags; a turn that is running is cut off."

    // The terminal that shows `ref` asks to remove it (the shell calls this on
    // the panel's `removeRequested`): the same question as d, for that session
    // and not the one under the cursor. The keyboard goes back to the terminal
    // when the dialog closes (it returns to where it was).
    function askRemove(ref) {
        askAbout(ref, "delete", "remove", "Delete", deleteText);
    }

    // The same for `respawnRequested` and r: the answer runs the respawn of
    // the list, which tells the terminal to wait for the session to return.
    function askRespawn(ref) {
        askAbout(ref, "respawn", "respawn", "Respawn", respawnText);
    }

    function askAbout(ref, action, verb, label, text) {
        if (!ref) {
            return;
        }
        askForSession(action, verb, label, text, {
            "agent": ref.agent,
            "id": ref.id
        });
    }

    // d and r ask only when the agent under the cursor offers the command.
    // `label` is the verb of the main button and of the title, `text` says what
    // goes. `target`, when given, is the session to ask about instead of the
    // one under the cursor.
    function askForSession(action, verb, label, text, target) {
        const ref = target ?? cursorRef();
        if (ref === null) {
            return;
        }
        dismissError();
        const title = titleOf(ref);
        agentsWithCommand(verb, agents => {
            if (!canAsk()) {
                // A key of the cursor's row meets what it is. A key of the
                // terminal comes from another panel: it says why nothing opened.
                if (target) {
                    showError(label + " not asked: a question, a form or the help is open in the list; close it and try again");
                }
                return;
            }
            if (!agents.has(ref.agent)) {
                showError(label + " unavailable for " + ref.agent);
                return;
            }
            askQuestion({
                "action": action,
                "ref": ref,
                "title": title,
                "heading": label + " \"" + title + "\"?",
                "text": text,
                "button": label
            });
        });
    }

    // Commands are optional contributions, independent of terminal support.
    // `onError(message)`, when given, takes the failure of the list in place of
    // the notice.
    function agentsWithCommand(verb, callback, onError) {
        Roost.call("plugins.list", {}, (error, result) => {
            if (error) {
                if (onError) {
                    onError(failure(error));
                } else {
                    showError("Cannot list the agents: " + failure(error));
                }
                return;
            }
            const suffix = "." + verb;
            // A command of a plugin that is no agent (`sessions.newSession`
            // is the panel's own) is no agent's command.
            const known = new Set();
            for (const plugin of result.plugins) {
                for (const agent of (plugin.contributes ?? {}).agents ?? []) {
                    known.add(agent.id);
                }
            }
            const agents = new Set();
            for (const plugin of result.plugins) {
                for (const command of (plugin.contributes ?? {}).commands ?? []) {
                    const agent = command.id.endsWith(suffix) ? command.id.slice(0, -suffix.length) : "";
                    if (known.has(agent)) {
                        agents.add(agent);
                    }
                }
            }
            callback(agents);
        });
    }

    // The command archives a row in Roost and stops it if the adapter can do
    // that. An archive that stops nothing can be undone (the same command in
    // the archive view), so it asks nothing; one that stops the agent cuts its
    // turn and asks. In the archive view it restores the row at once. `target`,
    // when given, is the session to archive instead of the one under the cursor.
    function askArchive(target) {
        const ref = target ? {
            "agent": target.agent,
            "id": target.id
        } : cursorRef();
        if (ref === null) {
            return;
        }
        dismissError();
        // The session decides, not the view: a terminal asks about its own.
        const known = sessionsList.sessionOf(ref);
        if (known ? known.archived : sessionsList.viewArchive) {
            sessionsList.setArchived(ref, false);
            return;
        }
        const title = titleOf(ref);
        agentsWithCommand("stop", agents => {
            if (!canAsk()) {
                return;
            }
            if (!agents.has(ref.agent)) {
                archiveSession(ref, title, false);
                return;
            }
            askQuestion({
                "action": "archive",
                "ref": ref,
                "title": title,
                "stop": true,
                "heading": "Archive \"" + title + "\"?",
                "text": "The session goes to the Archive and its agent is stopped; a turn that is running is cut off. In the Archive the same command brings the row back.",
                "button": "Archive and stop"
            });
        });
    }

    function runningCount(agents) {
        let count = 0;
        const rows = Roost.sessions.rowCount();
        for (let row = 0; row < rows; ++row) {
            const index = Roost.sessions.index(row, 0);
            if (agents.has(Roost.sessions.data(index, Qt.UserRole)) && Roost.sessions.data(index, Qt.UserRole + 4) === "working") {
                ++count;
            }
        }
        return count;
    }

    // The agents of the listed sessions, each once, in the order of the list.
    function listedAgents() {
        const agents = [];
        const rows = Roost.sessions.rowCount();
        for (let row = 0; row < rows; ++row) {
            const agent = Roost.sessions.data(Roost.sessions.index(row, 0), Qt.UserRole);
            if (agents.indexOf(agent) < 0) {
                agents.push(agent);
            }
        }
        return agents;
    }

    function askRespawnAll() {
        dismissError();
        agentsWithCommand("respawnAll", supported => {
            if (!canAsk()) {
                return;
            }
            const agents = listedAgents().filter(agent => supported.has(agent));
            if (agents.length === 0) {
                return;
            }
            askQuestion({
                "action": "respawnAll",
                "agents": agents,
                "heading": "Respawn all sessions?",
                "text": "The respawn-all command of the agent acts on all its sessions, the archived ones and those the search or the tab hides included, not only the listed ones (" + runningCount(supported) + " running now); turns that are running are cut off.",
                "button": "Respawn all"
            });
        });
    }

    function runConfirmed(asked) {
        switch (asked.action) {
        case "delete":
            deleteSession(asked.ref, asked.title);
            break;
        case "archive":
            archiveSession(asked.ref, asked.title, asked.stop);
            break;
        case "respawn":
            respawnSession(asked.ref, asked.title);
            break;
        case "respawnAll":
            respawnAll(asked.agents);
            break;
        }
    }

    // After the removal the window must not open the session again, so
    // `selected` goes first. The list forgets it once Roost.sessions has
    // dropped it. The notices name the session by the title it had when the
    // question was asked: it may be gone by the answer.
    function deleteSession(ref, title) {
        if (isSame(selected, ref)) {
            selected = null;
        }
        showNotice("Deleting…");
        runCommand(ref.agent, "remove", {
            "session": ref.id
        }, error => {
            if (error) {
                showError("Not deleted: " + failure(error), "Deleting…");
                return;
            }
            showNotice("\"" + title + "\" deleted");
            forgetPending = forgetPending.concat([ref]);
            drainForget();
        });
    }

    // Forgets the pending sessions that Roost.sessions no longer lists; not
    // while the list is being replaced or missing, when nothing is known.
    function drainForget() {
        if (resetting || !Roost.sessions.loaded) {
            return;
        }
        const left = [];
        for (const ref of forgetPending) {
            if (listed(ref)) {
                left.push(ref);
            } else {
                sessionsList.forget(ref);
            }
        }
        forgetPending = left;
    }

    // Archived at once; a failed stop leaves it archived and says so.
    function archiveSession(ref, title, stop) {
        sessionsList.setArchived(ref, true);
        if (isSame(selected, ref)) {
            selected = null;
        }
        if (!stop) {
            showNotice("\"" + title + "\" archived · restore it in the Archive");
            return;
        }
        showNotice("Stopping…");
        runCommand(ref.agent, "stop", {
            "session": ref.id
        }, error => {
            if (error) {
                showError("Not stopped: " + failure(error), "Stopping…");
                return;
            }
            showNotice("\"" + title + "\" archived and stopped");
        });
    }

    function respawnSession(ref, title) {
        showNotice("Respawning…");
        runCommand(ref.agent, "respawn", {
            "session": ref.id
        }, error => {
            if (error) {
                showError("Not respawned: " + failure(error), "Respawning…");
                return;
            }
            showNotice("\"" + title + "\" respawned");
            if (isSame(selected, ref)) {
                respawned(ref);
            }
        });
    }

    // One respawnAll for each agent. The open session is offered for reopening
    // whatever its state: the terminal waits `reopenWaitMs` for its attach to
    // end and gives up by itself if the command did not touch it.
    function respawnAll(agents) {
        const open = selected;
        const reopen = open !== null;
        let left = agents.length;
        let failed = "";
        showNotice("Respawning all…");
        for (const agent of agents) {
            // `{}`, not no args: a run without args is what this list's own
            // handler of the command takes (`agentCommand`).
            runCommand(agent, "respawnAll", {}, error => {
                if (error && failed === "") {
                    failed = failure(error);
                }
                if (!error && reopen && open.agent === agent && isSame(selected, open)) {
                    respawned(open);
                }
                if (--left === 0) {
                    if (failed === "") {
                        showNotice("Respawned all");
                    } else {
                        showError("Not respawned: " + failed, "Respawning all…");
                    }
                }
            });
        }
    }

    // The agent, the directory and the category of a new session: those of the
    // session under the cursor, the home directory without one.
    function newSessionBase() {
        const ref = sessionsList.cursorSession;
        const data = ref === null ? null : sessionData(ref);
        const category = sessionsList.cursorCategory;
        return {
            "agent": ref === null ? "" : ref.agent,
            "cwd": data && data.cwd ? data.cwd : homeDirectory(),
            "category": category === null ? "" : category
        };
    }

    function homeDirectory() {
        return decodeURIComponent(StandardPaths.writableLocation(StandardPaths.HomeLocation).toString().replace(/^file:\/\//, ""));
    }

    // `title`, when given, is the title of the session once it is listed.
    // `done(problem, trust)` is called once, when the agent has answered: with ""
    // for a session that started, else with the reason it did not (the caller
    // shows it). `trust` is null, or, when the agent refused a directory it does
    // not trust and kept the start to run in a terminal, {agent, cwd, home,
    // pending} (`home`: the directory is the home one); the caller asks. The agent is `preferredAgent`, or, unless `exact` (the form: the
    // user chose it), the first that can start a session when it cannot.
    // `flags` (the mode of the form) go to the agent's `newSession` as they
    // are; the agent keeps them with a start it refuses for an untrusted
    // directory, so the terminal that runs it later starts the same.
    function startSession(preferredAgent, cwd, task, category, title, done, exact = false, flags = []) {
        agentsWithCommand("newSession", agents => {
            if (agents.size === 0) {
                done("No agent can start a session", null);
                return;
            }
            if (exact && !agents.has(preferredAgent)) {
                done("Not started: " + (preferredAgent === "" ? "no agent chosen" : preferredAgent + " cannot start a session"), null);
                return;
            }
            const agent = agents.has(preferredAgent) ? preferredAgent : agents.values().next().value;
            runCommand(agent, "newSession", {
                "cwd": cwd,
                "prompt": task,
                "flags": flags
            }, (error, result) => {
                if (error) {
                    // A connection lost under the command: the agent may have
                    // started the session, and a second start would repeat it.
                    const data = error.data;
                    const untrusted = data?.reason === "untrusted" && typeof data.pending === "string" && data.pending !== "";
                    done((error.code === connectionLost ? "May have started: " : "Not started: ") + failure(error), untrusted ? {
                        "agent": agent,
                        "cwd": String(data.cwd ?? cwd),
                        "home": data.home === true,
                        "pending": data.pending
                    } : null);
                    return;
                }
                if (!result || typeof result.id !== "string" || result.id === "") {
                    done("Not started: " + agent + " answered without a session id", null);
                    return;
                }
                done("", null);
                const ref = {
                    "agent": result.agent || agent,
                    "id": result.id
                };
                showNotice("\"" + result.title + "\" started");
                if (category !== "") {
                    sessionsList.setCategory(ref, category);
                }
                if (title) {
                    sessionsList.rename(ref, title);
                }
            });
        }, message => done("Not started: " + message, null));
    }

    // The stored document: read on creation if connected and at every
    // connection (the window forgets its copy when the connection goes),
    // written as the model asks, by a merge patch of what it changed (the
    // document is shared with other lists and writers). When the connection
    // goes the list stops writing (storeLost) until the read at the next one:
    // what it holds may be older than the store's document; its edits made
    // meanwhile are kept over what the read brings.
    // The answer of a read sent before the connection went comes after it
    // (answers are delivered later, the loss at once): it is of the old
    // connection, and is dropped, or it would end the wait for the new read.
    property int storeGeneration: 0

    function readStore() {
        const generation = storeGeneration;
        Roost.store.get("sessions", (error, result) => {
            if (generation !== storeGeneration) {
                return;
            }
            if (error) {
                sessionsList.readFailed(error.message ? error.message : "the store read failed");
            } else {
                sessionsList.restore(result.document);
            }
        });
    }

    // The pending start is not a session of the list: the stored document does
    // not keep it, and the wait for the new session ends when the user opens
    // anything else.
    onSelectedChanged: {
        if (trusting !== null && !isPending(selected)) {
            trusting = null;
        }
        if (restored) {
            sessionsList.opened = isPending(selected) ? null : selected;
        }
    }

    // The sessions whose chat is loaded (design.md §18), by agent:
    // {"<agent>": [id]}. From `<agent>.chat.loaded`, kept nowhere else.
    property var loadedChats: ({})
    // The last ask of each agent: {"<agent>": {subscription}}. The answers and
    // events of a replaced ask are dropped.
    property var loadedAsks: ({})
    // Drops the lists of plugins that come after a disconnect.
    property int loadedGeneration: 0

    function setLoaded(agent, sessions) {
        loadedChats = Object.assign({}, loadedChats, {
            [agent]: Array.from(sessions ?? [])
        });
    }

    function forgetLoaded(agent) {
        if (loadedAsks[agent] !== undefined) {
            Roost.bus.unsubscribe(loadedAsks[agent].subscription);
            delete loadedAsks[agent];
        }
        setLoaded(agent, []);
    }

    function forgetAllLoaded() {
        loadedGeneration++;
        for (const agent of Object.keys(loadedAsks)) {
            forgetLoaded(agent);
        }
    }

    function askAgentLoaded(agent) {
        if (loadedAsks[agent] !== undefined) {
            Roost.bus.unsubscribe(loadedAsks[agent].subscription);
        }
        const ask = {};
        loadedAsks[agent] = ask;
        // An event that comes before the answer wins over it.
        let told = false;
        ask.subscription = Roost.bus.subscribe(agent + ".chat.loaded", root, (name, payload) => {
            if (loadedAsks[agent] === ask) {
                told = true;
                setLoaded(agent, payload?.sessions);
            }
        });
        runCommand(agent, "chat.loaded", {}, (error, result) => {
            if (loadedAsks[agent] === ask && !told) {
                setLoaded(agent, error ? [] : result?.sessions);
            }
        });
    }

    // Asks every agent that has the command. No command or a failed one: no
    // marks and no message. `restarted`: the agents of a new adapter, whose
    // marks are gone and who alone are asked. Without it every agent is asked
    // and keeps its marks until the answer.
    function askLoaded(restarted) {
        if (Roost.commands === null || Roost.bus === null || !Roost.connected) {
            return;
        }
        for (const agent of restarted ?? []) {
            forgetLoaded(agent);
        }
        const mine = loadedGeneration;
        agentsWithCommand("chat.loaded", agents => {
            if (mine !== loadedGeneration) {
                return;
            }
            if (restarted === undefined) {
                for (const agent of Object.keys(loadedAsks)) {
                    if (!agents.has(agent)) {
                        forgetLoaded(agent);
                    }
                }
            }
            for (const agent of agents) {
                if (restarted === undefined || restarted.includes(agent)) {
                    askAgentLoaded(agent);
                }
            }
        }, () => {});
    }

    // `Roost.commands` is null in a window that has no API (some tests).
    Component.onCompleted: {
        if (Roost.commands !== null) {
            Roost.commands.registerCommand("sessions.open", args => openSession(args));
        }
        registerAgentCommands();
        loadHelpKeys();
        askLoaded();
        if (Roost.connected) {
            readStore();
        }
        if (Roost.bus !== null) {
            // A new adapter has no chats and sends no event of that.
            Roost.bus.subscribe("session.adapterStarted", root, (name, payload) => root.askLoaded(Array.from(payload?.agents ?? [])));
        }
    }

    SessionsList {
        id: sessionsList

        objectName: "sessionsModel"
        instanceId: root.instanceId
        source: Roost.sessions
        sourceLoaded: Roost.sessions.loaded

        onSaveRequested: patch => {
            Roost.store.patch("sessions", patch, error => {
                sessionsList.saveFinished(error ? (error.message ? error.message : "the store write failed") : "");
            });
        }
        onReadyChanged: root.restoreOpened()
        onSourceLoadedChanged: root.restoreOpened()
        onCursorChanged: root.syncCursor()
        onEntriesChanged: root.searchChanged()
    }

    Timer {
        id: noticeTimer

        interval: root.noticeMs
        onTriggered: root.notice = ""
    }

    Connections {
        target: Roost

        function onPluginsChanged() {
            root.registerAgentCommands();
            root.askLoaded();
        }

        function onConnectedChanged() {
            if (Roost.connected) {
                if (root.newOpen && !root.newAgentsLoaded) {
                    root.askNewAgents();
                }
                root.readStore();
                root.loadHelpKeys();
                // The answer of plugins.list can come inside the hello, before
                // the window says it is connected: pluginsChanged then finds
                // the panel not connected, and no other comes.
                root.registerAgentCommands();
                root.askLoaded();
            } else {
                root.forgetAllLoaded();
                root.storeGeneration++;
                sessionsList.storeLost();
            }
        }
    }

    Connections {
        target: sessionsList

        function onDirectoryCompleted(typed, result) {
            root.directoryCompleted(typed, result);
        }

        function onDirectoriesProbed(exists) {
            root.favoriteExists = Object.assign({}, root.favoriteExists, exists);
        }

        function onFavoritesChanged() {
            root.favoriteAt = -1;
            if (root.newOpen) {
                sessionsList.probeDirectories(sessionsList.favorites);
            }
        }
    }

    Connections {
        target: Roost.store

        function onChanged(plugin, document) {
            if (plugin === "sessions") {
                sessionsList.restore(document);
            }
        }
    }

    // The pull requests of the sessions: the documents of the plugins with
    // `contributes.pullsSource` merged by PullsFeed (RoostPulls),
    // {"<agent>/<id>": [{number, repo, title, state, draft, url, checks, review}]}.
    // The mark shows their count and the worst state; a click opens the list,
    // PullsPopup of the plugin (the head of the terminal has the same). Without
    // that plugin, or while it has nothing, there is no mark.
    Item {
        id: pullsFeed

        visible: false

        property var map: ({})
        // The line `problem` of the document: gh is missing or not logged in.
        property string problem: ""
        // A PullsPopup that is never opened: its ordering and state words are
        // the ones of the list, so the mark does not repeat them. Null while
        // the plugin `pulls` is off.
        property var helper: null

        function makePopup(parent) {
            try {
                return Qt.createQmlObject("import RoostPulls\nPullsPopup {}", parent, "PullsPopup");
            } catch (error) {
                // The plugin `pulls` being off is a normal state, not a warning.
                console.info("sessions: no pull requests popup: " + error);
                return null;
            }
        }

        // The mark of a session: {text, color}, null without pull requests.
        // `7 PR`, and when some are in trouble the worst state with their
        // number: `7 PR · 1 failing` (failing, changes, pending).
        function summary(key) {
            const list = map[key] ?? [];
            if (helper === null || list.length === 0) {
                return null;
            }
            const ranks = list.map(pull => helper.classify(pull));
            const worst = ranks.reduce((a, b) => a.rank <= b.rank ? a : b);
            const trouble = worst.rank <= 2;
            const count = ranks.filter(one => one.rank === worst.rank).length;
            return {
                "short": list.length + " PR",
                "text": list.length + " PR" + (trouble ? " \u00b7 " + count + " " + worst.word : ""),
                "color": trouble ? helper.wordColor(worst.word) : Roost.theme.textSecondary
            };
        }

        Component.onCompleted: {
            helper = makePopup(pullsFeed);
            if (helper !== null) {
                // The merged documents of all the pull request sources.
                const feed = Qt.createQmlObject("import RoostPulls\nPullsFeed {}", pullsFeed, "PullsFeed");
                pullsFeed.map = Qt.binding(() => feed.map);
                pullsFeed.problem = Qt.binding(() => feed.problem);
            }
        }
    }

    Rectangle {
        objectName: "sessionsBackground"
        anchors.fill: parent
        color: Roost.theme.panelBackground
    }

    Connections {
        target: Roost.sessions

        function onListed(agent) {
            sessionsList.sourceListed(agent);
            root.checkTrusted();
        }

        function onModelAboutToBeReset() {
            root.resetting = true;
        }

        // SessionsModel emits modelReset before it updates `loaded`: settle
        // after the emit has returned.
        function onModelReset() {
            Qt.callLater(root.settle);
        }

        function onRowsRemoved() {
            root.dropGone();
            root.drainForget();
        }

        function onRowsInserted() {
            root.checkTrusted();
        }
    }

    function settle() {
        resetting = false;
        dropGone();
        restoreOpened();
        drainForget();
        checkTrusted();
    }

    // The question of a directory the agent does not trust: a copy of the
    // shell's ConfirmDialog (src/qml_api/ConfirmDialog.qml) with the panel's
    // controls, with RoostButton of Roost.Api. Esc and Cancel decline; the main button runs the same start
    // in the terminal view. The keyboard starts on Cancel.
    Dialog {
        id: trustDialog

        objectName: "sessionsTrustDialog"
        modal: true
        Overlay.modal: Rectangle {
            color: Roost.theme.scrim
        }
        width: Math.min(420, (Overlay.overlay ? Overlay.overlay.width : 420) - 2 * Roost.theme.windowMargin)
        anchors.centerIn: Overlay.overlay
        closePolicy: Popup.CloseOnEscape
        padding: Roost.theme.panelPadding
        title: "Trust this folder?"

        background: Rectangle {
            radius: Roost.theme.radiusCard
            color: Roost.theme.surface
            border.width: 1
            border.color: Roost.theme.line
        }

        header: Label {
            objectName: "sessionsTrustTitle"
            text: trustDialog.title
            font: Roost.theme.groupFont
            elide: Text.ElideRight
            padding: Roost.theme.panelPadding
            bottomPadding: 0
        }

        // TabFocusReason lights the ring of the focus (`visualFocus`).
        onAboutToShow: trustCancel.forceActiveFocus(Qt.TabFocusReason)
        // Esc, Cancel and a click away end here; the main button has taken
        // the question before it closes the dialog.
        onClosed: root.declineTrust()

        contentItem: Label {
            objectName: "sessionsTrustText"
            textFormat: Text.PlainText
            wrapMode: Text.Wrap
            text: {
                const ask = root.trustShown;
                if (ask === null) {
                    return "";
                }
                const home = ask.trust.home ? " Trust for the home directory lasts for this session only." : "";
                return "claude needs you to trust \"" + ask.trust.cwd + "\" before it can start a session there. \"Trust in terminal\" opens a terminal where claude shows what the folder enables and asks you." + home;
            }
        }

        footer: DialogButtonBox {
            padding: Roost.theme.panelPadding
            topPadding: 0
            spacing: Roost.theme.space
            background: null

            RoostButton {
                id: trustMain

                objectName: "sessionsTrustButton"
                text: "Trust in terminal"
                variant: "primary"
                DialogButtonBox.buttonRole: DialogButtonBox.AcceptRole
                onClicked: {
                    root.acceptTrust();
                    trustDialog.close();
                }
                KeyNavigation.tab: trustCancel
                KeyNavigation.backtab: trustCancel
            }

            RoostButton {
                id: trustCancel

                objectName: "sessionsTrustCancel"
                text: "Cancel"
                DialogButtonBox.buttonRole: DialogButtonBox.RejectRole
                onClicked: trustDialog.close()
                KeyNavigation.tab: trustMain
                KeyNavigation.backtab: trustMain
            }
        }
    }

    // The question of a command that cannot be taken back (d, r, R, x with a
    // stop): a copy of the shell's ConfirmDialog (src/qml_api/ConfirmDialog.qml)
    // with the panel's controls, like `trustDialog`. The main button is the
    // verb of the command, Esc and Cancel decline, and the keyboard starts on
    // Cancel, so that a key pressed by mistake does not run the command. On
    // close the keyboard returns to where it was.
    Dialog {
        id: questionDialog

        objectName: "sessionsQuestionDialog"
        modal: true
        Overlay.modal: Rectangle {
            color: Roost.theme.scrim
        }
        width: Math.min(420, (Overlay.overlay ? Overlay.overlay.width : 420) - 2 * Roost.theme.windowMargin)
        anchors.centerIn: Overlay.overlay
        closePolicy: Popup.CloseOnEscape
        padding: Roost.theme.panelPadding
        title: root.questionShown === null ? "" : root.questionShown.heading

        background: Rectangle {
            radius: Roost.theme.radiusCard
            color: Roost.theme.surface
            border.width: 1
            border.color: Roost.theme.line
        }

        header: Label {
            objectName: "sessionsQuestionTitle"
            text: questionDialog.title
            font: Roost.theme.groupFont
            textFormat: Text.PlainText
            wrapMode: Text.WrapAtWordBoundaryOrAnywhere
            padding: Roost.theme.panelPadding
            bottomPadding: 0
        }

        // The item that had the keyboard before the dialog took it.
        property Item keyboardBefore: null

        onAboutToShow: {
            keyboardBefore = root.Window.window ? root.Window.window.activeFocusItem : null;
            questionCancel.forceActiveFocus(Qt.TabFocusReason);
        }
        // Esc, Cancel and the main button end here; the main button has taken
        // the question before it closes the dialog. The keyboard goes back to
        // where it was, unless that item is gone, hidden or disabled: then to
        // the list.
        onClosed: {
            root.question = null;
            const before = keyboardBefore;
            keyboardBefore = null;
            if (root.newOpen || root.promptKind !== "") {
                return;
            }
            if (before !== null && before.visible && before.enabled) {
                before.forceActiveFocus();
            } else {
                root.focusList();
            }
        }

        // A Layout, not a bare wrapping Label: that one loops on implicitHeight.
        contentItem: ColumnLayout {
            Label {
                objectName: "sessionsQuestionText"
                Layout.fillWidth: true
                textFormat: Text.PlainText
                wrapMode: Text.Wrap
                text: root.questionShown === null ? "" : root.questionShown.text
            }
        }

        footer: DialogButtonBox {
            padding: Roost.theme.panelPadding
            topPadding: 0
            spacing: Roost.theme.space
            background: null

            RoostButton {
                id: questionMain

                objectName: "sessionsQuestionButton"
                text: root.questionShown === null ? "" : root.questionShown.button
                variant: "primary"
                DialogButtonBox.buttonRole: DialogButtonBox.AcceptRole
                onClicked: {
                    const asked = root.question;
                    root.question = null;
                    questionDialog.close();
                    if (asked !== null) {
                        root.runConfirmed(asked);
                    }
                }
                KeyNavigation.tab: questionCancel
                KeyNavigation.backtab: questionCancel
            }

            RoostButton {
                id: questionCancel

                objectName: "sessionsQuestionCancel"
                text: "Cancel"
                DialogButtonBox.buttonRole: DialogButtonBox.RejectRole
                onClicked: questionDialog.close()
                KeyNavigation.tab: questionMain
                KeyNavigation.backtab: questionMain
            }
        }
    }

    // The head: the filter chips with the counts of the view. The title, the
    // button of the lists and "New session" are in the header of the layout.
    Column {
        id: head

        objectName: "sessionsHead"
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        visible: !root.newOpen
        // The rows are cut at the panel edge, not drawn over its neighbour.
        clip: true

        // The current chip and the open title are DemiBold: `font:` cannot be
        // combined with `font.weight:` on one item, and a Control around them
        // would take the right button that goes to the menu of the panel, so the
        // font comes whole from `Roost.theme.withWeight`.
        Item {
            x: Roost.theme.panelPadding
            implicitWidth: chips.implicitWidth
            implicitHeight: chips.implicitHeight

            Row {
                id: chips

                spacing: Roost.theme.rowGap

                Repeater {
                    model: root.tabs

                    // A filter chip; a click on it selects the tab. It takes
                    // no focus: the list keeps the keyboard, and the tab is
                    // changed from it by sessions.nextTab.
                    delegate: RoostButton {
                        id: tab

                        required property var modelData
                        readonly property bool current: sessionsList.tab === modelData.name

                        function select() {
                            sessionsList.tab = modelData.name;
                            root.focusList();
                        }

                        objectName: "sessionsTab"
                        variant: "quiet"
                        focusPolicy: Qt.NoFocus
                        minHeight: Roost.theme.compactControlHeight
                        // The text of a chip starts where the title does (20),
                        // and three chips with counts of two digits fit the
                        // panel of 200.
                        leftPadding: Roost.theme.spaceSmall
                        rightPadding: Roost.theme.spaceSmall
                        topPadding: 0
                        bottomPadding: 0
                        font: Roost.theme.withWeight(Roost.theme.metaFont, current ? Font.DemiBold : Roost.theme.metaFont.weight, true)
                        text: modelData.label + " " + (sessionsList.counts[modelData.name] ?? 0)
                        onClicked: select()

                        contentItem: Text {
                            verticalAlignment: Text.AlignVCenter
                            color: tab.current ? Roost.theme.focus : Roost.theme.textSecondary
                            font: tab.font
                            text: tab.text
                        }

                        background: Rectangle {
                            radius: Roost.theme.radiusSmall
                            color: tab.current ? Roost.theme.selectedBackground : tab.hovered ? Roost.theme.hoverBackground : "transparent"
                        }
                    }
                }
            }
        }
    }

    ListView {
        id: list

        objectName: "sessionList"
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.leftMargin: Roost.theme.panelPadding
        anchors.rightMargin: Roost.theme.panelPadding
        anchors.top: head.bottom
        anchors.topMargin: Roost.theme.space
        // The list ends above the list of unavailable agents, and above the
        // footer.
        anchors.bottom: unavailable.visible ? unavailable.top : footer.top
        visible: !root.newOpen
        focus: true
        clip: true
        model: sessionsList
        spacing: Roost.theme.rowGap
        highlightMoveDuration: 0
        // The cursor is drawn by the delegate, which combines it with the
        // other signs of its row; the view only keeps the row in sight.
        highlight: null
        Accessible.role: Accessible.List
        Accessible.name: "Sessions"

        // The bar lies in the panel padding right of the list: the rows keep
        // their width, and nothing is reserved while the list fits. It is
        // visible whenever the list can scroll, not only while it moves (the
        // shared ScrollBar of Roost.Api).
        ScrollBar.vertical: ScrollBar {
            objectName: "sessionListBar"
            parent: list.parent
            anchors.top: list.top
            anchors.bottom: list.bottom
            anchors.left: list.right
            anchors.leftMargin: Roost.theme.spaceSmall
            // The bar left the list for the padding: it follows the list's
            // `visible` (the new-session form hides the list) itself.
            visible: list.visible && list.contentHeight > list.height && list.height > width
            // The wheel over the bar is the wheel over the list.
            WheelHandler {
                acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad
                onWheel: event => {
                    const top = list.originY;
                    const bottom = top + list.contentHeight - list.height;
                    list.contentY = Math.max(top, Math.min(bottom, list.contentY - event.angleDelta.y));
                }
            }
        }

        // A session card is dragged to a category with the mouse or the
        // touchpad (the state is `root.dragRef`). One handler on the list, not
        // one per row: the view drops the delegates that scroll out of sight,
        // which would end a drag held by one of them. The handler moves
        // nothing itself (`target: null`); a tap is still the TapHandler of
        // the row. A touch screen does not drag: there a move flicks the list.
        // The archive and what asks for the keyboard (help, a question, the
        // prompt) take no drag, and neither does a press on a header or in a
        // gap, or while the list is replaced: the view then flicks as it did.
        // A handler cannot refuse a press once it holds the grab, so
        // `cardHover` says beforehand, from where the pointer rests (`cardPress`
        // is down while the button is), whether `cardDrag` is on for the next
        // press.
        PointHandler {
            id: cardPress

            acceptedButtons: Qt.LeftButton
            acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad
            onActiveChanged: cardHover.update()
        }

        HoverHandler {
            id: cardHover

            property bool onCard: false

            // Where the pointer rests; not while the button is down, when the
            // press has said already and the pointer may move over anything.
            function update() {
                if (!cardPress.active) {
                    onCard = hovered && root.dragStartsAt(list.mapFromItem(null, point.scenePosition));
                }
            }

            acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad
            onPointChanged: update()
            onHoveredChanged: update()
        }

        // A drag that is cut short (Esc, the grab taken by another handler,
        // the window deactivated, a cancel) writes nothing: only the release
        // of the button drops (`endDrag`).
        DragHandler {
            id: cardDrag

            acceptedButtons: Qt.LeftButton
            acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad
            target: null
            enabled: cardHover.onCard && !sessionsList.viewArchive && sessionsList.sortMode === "category" && !root.helpOpen && root.question === null && root.promptKind === ""
            // Help, the prompt or the question opened in the middle of a drag
            // cut it short: Qt ungrabs at the next event, and if that is the
            // release, `onGrabChanged` would drop. While the button is down
            // `cardHover.onCard` is frozen, so nothing else turns this off
            // during an ordinary drag.
            onEnabledChanged: {
                if (!enabled) {
                    root.clearDrag();
                }
            }
            // In the coordinates of the window, mapped to the list's view: a
            // handler declared in a Flickable sits in its content, whose
            // coordinates move with the scroll.
            // The centroid of a point that is let go is not the pointer: only an
            // active drag follows it.
            onCentroidChanged: {
                if (active) {
                    root.moveDrag(list.mapFromItem(null, centroid.scenePosition));
                }
            }
            onActiveChanged: {
                if (active) {
                    root.beginDrag(list.mapFromItem(null, centroid.scenePressPosition), list.mapFromItem(null, centroid.scenePosition));
                }
            }
            // The end of the grab says how the drag ended: the release of the
            // button drops, any other loss of the exclusive grab (a cancel, an
            // ungrab without the release: the window deactivated, another
            // handler taking the grab) does not. `active` goes false before
            // it, in both cases, and cannot tell them apart.
            onGrabChanged: (transition, point) => {
                if (transition === PointerDevice.UngrabExclusive && point.state === EventPoint.Released) {
                    root.endDrag();
                } else if (transition === PointerDevice.UngrabExclusive || transition === PointerDevice.CancelGrabExclusive) {
                    root.clearDrag();
                }
            }
        }

        // The view moves under a pointer that rests (wheel, keys, autoscroll).
        onContentYChanged: cardHover.update()

        // The model owns the cursor: whatever the view does to its index
        // (rows inserted, removed) is put back.
        onCurrentIndexChanged: Qt.callLater(root.syncCursor)
        onCountChanged: Qt.callLater(root.syncCursor)

        // The keys of the list are commands of the plugin (`sessions.next` on
        // Down and the rest, design.md §16): the window runs them before the key
        // gets here, and `listCommand` is their handler. What is left here: Esc. With the help open every key is taken, and
        // Esc closes it (the key of the command `sessions.help` closes it
        // too). A new session is `sessions.newSession` (the form), not a key
        // of the list.
        Keys.onPressed: event => {
            const plain = event.modifiers === Qt.NoModifier;
            if (event.key === Qt.Key_Escape && root.dragRef !== null) {
                // Esc during a drag: nothing is written, the button may stay
                // down.
                root.clearDrag();
                event.accepted = true;
            } else if (root.helpOpen) {
                // A held Esc closes it once, not through the keys behind.
                if (!event.isAutoRepeat && event.key === Qt.Key_Escape) {
                    root.helpOpen = false;
                }
                event.accepted = true;
            } else if (event.key === Qt.Key_Escape && plain && sessionsList.query !== "") {
                // Esc drops the search the Enter of the prompt kept.
                sessionsList.query = "";
                event.accepted = true;
            } else if (event.key === Qt.Key_Escape && plain && root.noticeError !== "") {
                // Esc takes a failure of a command away.
                root.dismissError();
                event.accepted = true;
            }
        }

        // Enter, on the main keys and on the keypad.
        // A held Enter (auto-repeat) does nothing: it would go on into the
        // terminal, and there reopen an ended or failed session at once.
        Keys.onReturnPressed: event => {
            event.accepted = true;
            if (!event.isAutoRepeat) {
                root.openCurrent();
            }
        }
        Keys.onEnterPressed: event => {
            event.accepted = true;
            if (!event.isAutoRepeat) {
                root.openCurrent();
            }
        }

        delegate: Item {
            id: row

            required property int index
            required property var model

            readonly property bool isHeader: model.kind === "header"
            readonly property bool isOpen: !isHeader && root.isSame(root.selected, {
                "agent": model.agent,
                "id": model.id
            })
            // The signs of a row (design.md §18), each on its own:
            // the cursor, an unread session, a session that waits.
            readonly property bool isCursor: index === list.currentIndex
            // The mark of the pull requests of the session (plugin pulls), or null.
            readonly property string pullsKey: isHeader ? "" : model.agent + "/" + model.id
            readonly property var pull: isHeader ? null : pullsFeed.summary(pullsKey)
            readonly property bool isUnread: !isHeader && model.unread
            // The chat of the session is loaded: it opens at once.
            readonly property bool isLoaded: !isHeader && (root.loadedChats[model.agent] ?? []).includes(model.id)
            // A new stamp of the wait: the clock of the rows starts from it,
            // not from the phase of the minute timer.
            readonly property double waitingStamp: isHeader ? 0 : (model.waitingSince || 0)
            onWaitingStampChanged: {
                if (waitingStamp > 0) {
                    root.nowMs = Date.now();
                }
            }
            // The title is being edited in this row (`e`, the pencil).
            readonly property bool isRenaming: !isHeader && root.promptKind === "rename" && root.isSame(root.promptRef, {
                "agent": model.agent,
                "id": model.id
            })
            // A row made while the edit is open (it was scrolled to).
            Component.onCompleted: Qt.callLater(renameInput.begin)
            // The row is gone while its field is open: the edit is dropped,
            // or the keys of the list would stay taken.
            Component.onDestruction: {
                if (isRenaming) {
                    Qt.callLater(root.cancelPrompt);
                }
            }
            readonly property bool isWaiting: !isHeader && (model.state === "blocked" || model.state === "needs_input")
            // The second line of a session; in the compact view only under the
            // cursor.
            readonly property bool showsDetail: !isHeader && (!sessionsList.compact || index === sessionsList.cursorRow)

            // The cursor ring is drawn only while the list has the keyboard.
            readonly property bool ringShown: isCursor && list.activeFocus
            // The colour of the category of the row; none for no category.
            readonly property bool hasCategoryColor: model.colorIndex >= 0
            readonly property color categoryColor: hasCategoryColor ? root.categoryColors[model.colorIndex % root.categoryColors.length] : "transparent"
            // The room of a row above and below its text.
            readonly property real textPadding: 6 // grid-exception: 18-style.md, row of the list
            readonly property real inset: Math.max(0, Math.min(15, (height - 12) / 2))

            // The mark drops its state words (the colour keeps the state) when
            // the title would be left under 60 px beside the full mark: a
            // list at its narrow width.
            readonly property bool pullShort: row.pull !== null && lines.width - fullPullText.advanceWidth - 8 < 60
            TextMetrics {
                id: fullPullText

                font: Roost.theme.metaFont
                text: row.pull === null ? "" : row.pull.text
            }

            width: ListView.view.width
            // What a screen reader says of the row: the words of its lines
            // and the signs that are drawn, not the picture.
            Accessible.role: Accessible.ListItem
            Accessible.name: isHeader ? (model.category === "" ? "Uncategorized" : root.oneLine(model.category)) + ", " + model.count + (model.folded ? ", folded" : "") : [root.oneLine(model.title), root.detailWord(model), root.oneLine(model.cwd)].concat(isOpen ? ["open"] : [], isUnread ? ["unread"] : [], isLoaded ? ["chat loaded"] : []).join(", ")
            Accessible.selectable: true
            Accessible.selected: isCursor
            // A row is as high as its text needs and not lower than the row of
            // the style (`rowHeight`, a header 34): a large interface font
            // makes the row taller, not the next one overlap. In the compact
            // view a session row is as high as its text: the title alone, or
            // with the second line under the cursor.
            height: isHeader ? Math.max(Roost.theme.controlHeight, headerText.implicitHeight + 8) : sessionsList.compact ? lines.implicitHeight + 2 * textPadding : Math.max(Roost.theme.rowHeight, lines.implicitHeight + 2 * textPadding)

            // The line between the pinned categories and the rest: on the
            // top edge of the first unpinned header, declared before the
            // background and the ring so they cover it, and it takes no height.
            Rectangle {
                objectName: "pinnedRule"
                visible: row.isHeader && row.model.startsUnpinned
                x: 12
                y: 0
                width: parent.width - 24
                height: 1
                color: Roost.theme.line
            }

            // The ground of the row: the open one is `selectedBackground`
            // whether the cursor is on it or not; the cursor is the focused or
            // unfocused tone of the list; a row under the mouse is lighter.
            Rectangle {
                id: rowBackground

                objectName: "rowBackground"
                anchors.fill: parent
                radius: Roost.theme.radiusControl
                color: row.isOpen ? Roost.theme.selectedBackground : row.isCursor ? (list.activeFocus ? Roost.theme.cursorFocused : Roost.theme.cursorUnfocused) : rowHover.hovered && !row.isHeader ? Roost.theme.hoverBackground : "transparent"
            }

            HoverHandler {
                id: rowHover
            }

            // A drag of a card: the dragged session's row is dimmed, and the
            // category that takes it (its header and its rows) is tinted,
            // the header ringed.
            readonly property bool isDragSource: !isHeader && root.dragRef !== null && root.isSame(root.dragRef, {
                "agent": model.agent,
                "id": model.id
            })
            readonly property bool isDropTarget: root.dropCategory !== null && model.category === root.dropCategory
            opacity: isDragSource ? 0.4 : 1

            Rectangle {
                objectName: "dropTint"
                visible: row.isDropTarget
                anchors.fill: parent
                radius: Roost.theme.radiusControl
                // The accent, faint by opacity, over the ground of the row: the
                // open and the cursor row keep their own ground in sight.
                color: Roost.theme.accent
                opacity: 0.12
            }

            Rectangle {
                objectName: "dropRing"
                visible: row.isDropTarget && row.isHeader
                anchors.fill: parent
                radius: Roost.theme.radiusControl
                color: "transparent"
                border.width: Roost.theme.cursorRingWidth
                border.color: Roost.theme.accent
            }

            // The header of a category with a colour: a faint tint of the
            // colour over the row (the cursor row keeps its own ground) below
            // the line of the pinned categories, and a bar of the colour at
            // the left.
            Rectangle {
                objectName: "headerTint"
                visible: row.isHeader && row.hasCategoryColor && !row.isCursor
                y: row.model.startsUnpinned ? 1 : 0
                width: parent.width
                height: parent.height - y
                radius: Roost.theme.radiusControl
                // The colour of the category itself, faint by opacity: no
                // colour is made in QML (tools/check_qml_colors.sh).
                color: row.categoryColor
                opacity: 0.1
            }

            // Moved right of the ring while the ring is drawn, as the bar of
            // the open session.
            Rectangle {
                objectName: "categoryBar"
                visible: row.isHeader && row.hasCategoryColor
                x: row.ringShown ? 4 : 1
                y: row.inset
                width: 4
                height: parent.height - 2 * row.inset
                radius: 2
                color: row.categoryColor
            }

            // The open session: a bar at the left edge, moved right of the
            // ring while the ring is drawn.
            Rectangle {
                objectName: "openBar"
                visible: row.isOpen
                x: row.ringShown ? 4 : 1
                y: row.inset
                width: 3
                height: parent.height - 2 * row.inset
                radius: 2
                color: Roost.theme.accent
            }

            // The cursor: a ring inside the row, only while the list has the
            // keyboard focus.
            Rectangle {
                objectName: "cursorRing"
                visible: row.ringShown
                anchors.fill: parent
                radius: Roost.theme.radiusControl
                color: "transparent"
                border.width: Roost.theme.cursorRingWidth
                border.color: Roost.theme.focus
            }

            // A header: the folded or unfolded mark and the category
            // ("Uncategorized" for none), and at the right the marks of a
            // pinned category and of the unread sessions of a folded one,
            // then the number of its sessions. The colour of the category is
            // the tint and the bar behind.
            // Tabler Icons, icons/outline/chevron-down.svg and chevron-right.svg
            // (THIRD_PARTY_LICENSES).
            Icon {
                objectName: "foldMark"
                visible: row.isHeader
                x: 12
                anchors.verticalCenter: parent.verticalCenter
                color: Roost.theme.text
                paths: row.isHeader && row.model.folded ? '<path d="M9 6l6 6l-6 6"/>' : '<path d="M6 9l6 6l6 -6"/>'
            }

            Label {
                id: headerText

                objectName: "headerTitle"
                visible: row.isHeader
                x: 12 + 16 + 4
                anchors.verticalCenter: parent.verticalCenter
                width: Math.min(implicitWidth, Math.max(0, marks.x - 8 - x))
                textFormat: Text.PlainText
                elide: Text.ElideRight
                color: Roost.theme.text
                font: Roost.theme.groupFont
                text: row.isHeader ? (row.model.category === "" ? "Uncategorized" : root.oneLine(row.model.category)) : ""
            }

            Row {
                id: marks

                visible: row.isHeader
                anchors.right: parent.right
                anchors.rightMargin: 12
                anchors.verticalCenter: parent.verticalCenter
                spacing: Roost.theme.space

                // Tabler Icons, icons/outline/pin.svg (THIRD_PARTY_LICENSES).
                Icon {
                    objectName: "pinMark"
                    visible: row.isHeader && row.model.pinned
                    anchors.verticalCenter: parent.verticalCenter
                    size: 14
                    color: Roost.theme.textSecondary
                    paths: '<path d="M15 4.5l-4 4l-4 1.5l-1.5 1.5l7 7l1.5 -1.5l1.5 -4l4 -4"/><path d="M9 15l-4.5 4.5"/><path d="M14.5 4l5.5 5.5"/>'
                }

                // The dot of an unread row and the number of such sessions.
                Row {
                    objectName: "headerUnread"
                    visible: row.isHeader && row.model.folded && row.model.unreadCount > 0
                    anchors.verticalCenter: parent.verticalCenter
                    spacing: Roost.theme.spaceSmall

                    Rectangle {
                        anchors.verticalCenter: parent.verticalCenter
                        width: 8
                        height: 8
                        radius: 4
                        color: Roost.theme.accent
                    }

                    Label {
                        objectName: "headerUnreadCount"
                        color: Roost.theme.accent
                        font: Roost.theme.metaFont
                        text: row.isHeader ? String(row.model.unreadCount) : ""
                    }
                }

                // The digits of one width, so that the counts line up.
                Label {
                    objectName: "headerCount"
                    color: Roost.theme.textSecondary
                    font: Roost.theme.withWeight(Roost.theme.metaFont, Roost.theme.metaFont.weight, true)
                    text: row.isHeader ? String(row.model.count) : ""
                }
            }

            // Unread: a dot at the right edge of the row.
            Rectangle {
                objectName: "unreadDot"
                visible: row.isUnread
                anchors.right: parent.right
                anchors.rightMargin: 12
                anchors.verticalCenter: parent.verticalCenter
                width: 6
                height: 6
                radius: 3
                color: Roost.theme.accent
            }

            // The icon of the agent of the session, at the left of the title
            // line; the user's folder agent-icons overrides the bundled one.
            Image {
                id: agentIcon

                // The agent whose file of the user failed to load: its row
                // shows the bundled icon instead of an empty gap.
                property string failedAgent: ""
                readonly property bool bundledOnly: !row.isHeader && failedAgent === row.model.agent

                objectName: "agentIcon"
                visible: !row.isHeader
                x: 12
                y: Math.round(lines.y + (titleText.implicitHeight - height) / 2)
                width: 16
                height: 16
                fillMode: Image.PreserveAspectFit
                sourceSize.height: 32
                smooth: false
                asynchronous: false
                source: row.isHeader ? "" : bundledOnly ? sessionsList.bundledAgentIcon(row.model.agent) : sessionsList.agentIcon(row.model.agent)
                onStatusChanged: {
                    if (status === Image.Error && !row.isHeader && !bundledOnly)
                        failedAgent = row.model.agent;
                }
            }

            // The chat of the session is loaded: a flame under the icon of the
            // agent. Not a button: a click on it is a click on the row.
            // Tabler Icons, icons/outline/flame.svg (THIRD_PARTY_LICENSES).
            Icon {
                id: loadedMark

                objectName: "loadedMark"
                visible: row.showsDetail && row.isLoaded
                x: agentIcon.x + Math.round((agentIcon.width - width) / 2)
                y: agentIcon.y + agentIcon.height + 2
                size: 12
                color: Roost.theme.textSecondary
                paths: '<path d="M12 10.941c2.333 -3.308 .167 -7.823 -1 -8.941c0 3.395 -2.235 5.299 -3.667 6.706c-1.43 1.408 -2.333 3.294 -2.333 5.588c0 3.704 3.134 6.706 7 6.706c3.866 0 7 -3.002 7 -6.706c0 -1.712 -1.232 -4.403 -2.333 -5.588c-2.084 3.353 -3.257 3.353 -4.667 2.235"/>'

                HoverHandler {
                    id: loadedHover

                    margin: 6
                }

                ToolTip.visible: loadedHover.hovered
                ToolTip.delay: 600
                ToolTip.text: "Chat is loaded and opens at once"
            }

            // The title and the second line, centred in the row.
            Column {
                id: lines

                visible: !row.isHeader
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.leftMargin: 36
                // The dot of an unread session keeps its own place.
                anchors.rightMargin: row.isUnread ? 26 : 12
                anchors.verticalCenter: parent.verticalCenter

                Label {
                    id: titleText

                    objectName: "sessionTitle"
                    textFormat: Text.PlainText
                    width: Math.max(0, parent.width - (pullMark.visible ? pullMark.implicitWidth + 8 : 0))
                    elide: Text.ElideRight
                    color: row.isOpen ? Roost.theme.accent : Roost.theme.text
                    font: row.isOpen ? Roost.theme.withWeight(Roost.theme.rowFont, Font.DemiBold) : Roost.theme.rowFont
                    text: row.isHeader ? "" : root.oneLine(row.model.title)
                    // Keeps its place (the row keeps its height) under the field.
                    opacity: row.isRenaming ? 0 : 1
                }

                // The second line: the state word (or the waiting time) is never
                // cut, the folder (shortened, see SessionsList.shortPath) takes the
                // rest of the width and is cut in the middle. The height is set, or
                // it is 0 until the next frame and the row of the list grows then.
                Row {
                    width: parent.width
                    height: row.showsDetail ? Math.max(detailText.implicitHeight, detailPath.implicitHeight) : 0

                    Label {
                        id: detailText

                        objectName: "sessionDetail"
                        textFormat: Text.PlainText
                        visible: row.showsDetail
                        // Whole unless the word alone is wider than the line.
                        width: Math.min(implicitWidth, parent.width)
                        elide: Text.ElideRight
                        color: row.isWaiting ? Roost.theme.attention : Roost.theme.textSecondary
                        font: Roost.theme.smallFont
                        text: row.isHeader ? "" : root.oneLine(root.detailWord(row.model))
                    }

                    Label {
                        id: detailSeparator

                        objectName: "sessionDetailSeparator"
                        textFormat: Text.PlainText
                        visible: row.showsDetail && detailPath.text !== "" && detailText.width + implicitWidth < parent.width
                        color: detailText.color
                        font: Roost.theme.smallFont
                        text: " · "
                    }

                    Label {
                        id: detailPath

                        objectName: "sessionDetailPath"
                        textFormat: Text.PlainText
                        width: Math.max(0, parent.width - detailText.width - detailSeparator.implicitWidth)
                        visible: row.showsDetail && text !== ""
                        elide: Text.ElideMiddle
                        color: detailText.color
                        font: Roost.theme.smallFont
                        text: row.isHeader ? "" : sessionsList.shortPath(root.oneLine(row.model.cwd))

                        // The short form is not unique: the full folder is the tip.
                        HoverHandler {
                            id: pathHover
                        }

                        ToolTip.visible: pathHover.hovered && text !== ""
                        ToolTip.delay: 600
                        ToolTip.text: row.isHeader ? "" : root.oneLine(row.model.cwd)
                    }
                }
            }

            // The field of the title: where the title is, in a frame (the
            // buttons and the mark of the pull requests are hidden). Enter saves (an empty name restores the title of the
            // agent), Esc and the loss of the focus cancel.
            Rectangle {
                objectName: "sessionRenameFrame"
                visible: row.isRenaming
                x: renameInput.x - 4
                y: renameInput.y - 2
                width: renameInput.width + 8
                height: renameInput.height + 4
                radius: Roost.theme.radiusControl
                color: Roost.theme.inputBackground
                border.width: renameInput.activeFocus ? Roost.theme.cursorRingWidth : 1
                border.color: renameInput.activeFocus ? Roost.theme.focus : Roost.theme.controlBorder
            }

            TextInput {
                id: renameInput

                objectName: "sessionRenameInput"
                visible: row.isRenaming
                Accessible.name: "Name"
                x: lines.x + titleText.x
                y: lines.y + titleText.y
                // The frame is 4 px wider each side; the right edge keeps the room of the title.
                width: lines.width - 8
                height: titleText.height
                verticalAlignment: TextInput.AlignVCenter
                clip: true
                font: titleText.font
                color: root.textColor
                selectionColor: Roost.theme.selection
                selectedTextColor: Roost.theme.textStrong
                selectByMouse: true
                // Focus is asked once the field is visible. A hidden field must
                // not stay the focus item of the list: it has an input method,
                // and the keys of the list would be taken for typing.
                onVisibleChanged: {
                    if (visible) {
                        begin();
                    } else {
                        focus = false;
                    }
                }
                onActiveFocusChanged: {
                    if (!activeFocus && row.isRenaming && Window.active) {
                        root.cancelPrompt();
                    }
                }

                function begin() {
                    if (row.isRenaming) {
                        text = root.titleOf(root.promptRef);
                        forceActiveFocus();
                        // All of it selected, the caret at the start: a long
                        // title shows its beginning.
                        select(text.length, 0);
                    }
                }

                // Not `onAccepted`: a TextInput lets Enter go on to its
                // parents, and the Enter of the list would open the session.
                Keys.onReturnPressed: event => {
                    event.accepted = true;
                    root.submitPrompt(text);
                }
                Keys.onEnterPressed: event => {
                    event.accepted = true;
                    root.submitPrompt(text);
                }
                Keys.onEscapePressed: root.cancelPrompt()
                // Tab does not leave the field: it would take the keyboard to
                // the list and drop what was typed.
                Keys.onTabPressed: event => event.accepted = true
                Keys.onBacktabPressed: event => event.accepted = true
            }

            // The pull requests of the session: `7 PR · 1 failing`; a click
            // opens their list under the mark. It takes no focus: the list
            // keeps the keyboard, and the command pulls.show opens the list.
            RoostButton {
                id: pullMark

                // Made on the first click, a child of the mark.
                property var popup: null
                // The colour of the words: the worst trouble's.
                property color color: row.pull === null ? Roost.theme.textSecondary : row.pull.color

                objectName: "sessionPull"
                variant: "quiet"
                focusPolicy: Qt.NoFocus
                visible: !row.isHeader && !row.isRenaming && row.pull !== null
                anchors.right: parent.right
                // At the right edge of the row, hovered or not.
                anchors.rightMargin: row.isUnread ? 30 : 12
                y: Math.round(lines.y + (titleText.implicitHeight - height) / 2)
                minHeight: 0
                // RoostButton binds the left and the right padding by name,
                // `padding` does not reach them.
                padding: 0
                leftPadding: 0
                rightPadding: 0
                font: Roost.theme.metaFont
                text: row.pull === null ? "" : row.pullShort ? row.pull.short : row.pull.text
                // The full text, also when the words are dropped.
                Accessible.name: "Pull requests " + (row.pull === null ? "" : row.pull.text)
                onClicked: openList()

                function openList() {
                    if (pullMark.popup === null) {
                        const popup = pullsFeed.makePopup(pullMark);
                        if (popup === null) {
                            return;
                        }
                        popup.pulls = Qt.binding(() => pullsFeed.map[row.pullsKey] ?? []);
                        popup.problem = Qt.binding(() => pullsFeed.problem);
                        popup.maxWidth = Qt.binding(() => root.width - 32);
                        pullMark.popup = popup;
                    }
                    pullMark.popup.open();
                }

                contentItem: Text {
                    textFormat: Text.PlainText
                    font: pullMark.font
                    color: pullMark.color
                    text: pullMark.text
                }

                background: Item {}
            }

            // Rename and delete of the row, shown only under the mouse: what
            // the commands of the list do for this session (the same field in
            // the row, the same dialog), not for the row under the cursor. They
            // take no focus: the list keeps the keyboard until the field or the
            // dialog takes it.
            // The buttons are no taller than the title line: they and their
            // cover never reach the second line.
            // The buttons lie over the right end of the title line, on the
            // colour of the row: a title under them is covered, not
            // re-elided, so the row does not jump on hover. With a mark of
            // pull requests they lie left of it, 4 px from it.
            Rectangle {
                objectName: "sessionActionsCover"
                visible: rowActions.visible
                anchors.right: rowActions.right
                anchors.rightMargin: -Roost.theme.spaceSmall
                y: rowActions.y
                width: rowActions.width + 8
                height: rowActions.height
                radius: Roost.theme.radiusControl
                color: Roost.theme.surface

                Rectangle {
                    anchors.fill: parent
                    radius: parent.radius
                    color: rowBackground.color
                }
            }

            Row {
                id: rowActions

                objectName: "sessionActions"
                visible: !row.isHeader && !row.isRenaming && rowHover.hovered
                anchors.right: parent.right
                anchors.rightMargin: row.pull !== null ? (row.isUnread ? 30 : 12) + pullMark.implicitWidth + 4 : row.isUnread ? 26 : 8
                y: Math.round(lines.y + (titleText.implicitHeight - height) / 2)

                RoostIconButton {
                    objectName: "sessionRename"
                    implicitWidth: 22
                    minHeight: 0
                    height: titleText.implicitHeight
                    iconSize: 12
                    focusPolicy: Qt.NoFocus
                    tip: "Rename"
                    key: {
                        Roost.keymapRevision;
                        return Roost.keyOf("sessions.rename");
                    }
                    // Tabler Icons, icons/outline/pencil.svg (THIRD_PARTY_LICENSES).
                    paths: '<path d="M4 20h4l10.5 -10.5a2.828 2.828 0 1 0 -4 -4l-10.5 10.5v4"/><path d="M13.5 6.5l4 4"/>'
                    onClicked: root.openRename({
                        "agent": row.model.agent,
                        "id": row.model.id
                    })
                }

                RoostIconButton {
                    objectName: "sessionDelete"
                    implicitWidth: 22
                    minHeight: 0
                    height: titleText.implicitHeight
                    iconSize: 12
                    focusPolicy: Qt.NoFocus
                    tip: "Delete"
                    key: {
                        Roost.keymapRevision;
                        return row.isHeader ? "" : Roost.keyOf(row.model.agent + ".remove");
                    }
                    // Tabler Icons, icons/outline/trash.svg (THIRD_PARTY_LICENSES).
                    paths: '<path d="M4 7l16 0"/><path d="M10 11l0 6"/><path d="M14 11l0 6"/><path d="M5 7l1 12a2 2 0 0 0 2 2h8a2 2 0 0 0 2 -2l1 -12"/><path d="M9 7v-3a1 1 0 0 1 1 -1h6a1 1 0 0 1 1 1v3"/>'
                    // An open edit or prompt ends first: the question is refused while one is open.
                    onClicked: {
                        if (root.promptKind !== "") {
                            root.cancelPrompt();
                        }
                        root.askRemove({
                            "agent": row.model.agent,
                            "id": row.model.id
                        });
                    }
                }
            }

            TapHandler {
                onTapped: {
                    if (row.isHeader) {
                        root.tapHeader(row.index, row.model.category, row.model.folded);
                        return;
                    }
                    sessionsList.setCursorRow(row.index);
                    root.syncCursor();
                    root.focusList();
                    root.openCurrent();
                }
            }
        }
    }

    // The scroll of the list while a card is dragged near its edge.
    Timer {
        interval: 16
        repeat: true
        running: root.dragRef !== null
        onTriggered: root.scrollForDrag()
    }

    // The copy of the card that follows the pointer while it is dragged: over
    // the list and the rest of the panel, takes no input. Its corner is a
    // `panelGap` down and right of the pointer, so that the row under the
    // pointer (its name, its ring) stays in sight.
    Rectangle {
        objectName: "dragGhost"
        visible: root.dragRef !== null
        z: 10
        x: list.x + root.dragPoint.x + Roost.theme.panelGap
        y: list.y + root.dragPoint.y + Roost.theme.panelGap
        width: root.dragSize.width
        height: root.dragSize.height
        radius: Roost.theme.radiusControl
        color: Roost.theme.surface
        border.width: 1
        border.color: Roost.theme.line
        opacity: 0.85
        Accessible.ignored: true

        Image {
            x: 12
            y: Math.round(ghostLines.y + (ghostTitle.implicitHeight - height) / 2)
            width: 16
            height: 16
            fillMode: Image.PreserveAspectFit
            sourceSize.height: 32
            smooth: false
            source: root.dragRef === null ? "" : sessionsList.agentIcon(root.dragAgent)
        }

        Column {
            id: ghostLines

            anchors.left: parent.left
            anchors.right: parent.right
            anchors.leftMargin: 36
            anchors.rightMargin: 12
            anchors.verticalCenter: parent.verticalCenter

            Label {
                id: ghostTitle

                objectName: "dragGhostTitle"
                textFormat: Text.PlainText
                width: parent.width
                elide: Text.ElideRight
                color: Roost.theme.text
                font: Roost.theme.rowFont
                text: root.dragTitle
            }

            Label {
                textFormat: Text.PlainText
                width: parent.width
                visible: !sessionsList.compact
                elide: Text.ElideMiddle
                color: Roost.theme.textSecondary
                font: Roost.theme.smallFont
                text: root.dragDetail
            }
        }
    }

    // The form of a new session, in place of the head and the list. Tab and
    // Shift+Tab walk its controls; Esc, or the arrow back in the header, cancels it. The
    // draft is kept in `draft*` of the panel.
    FocusScope {
        id: newForm

        objectName: "sessionsNewForm"
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        // The form ends above the list of unavailable agents, as the list does.
        anchors.bottom: unavailable.visible ? unavailable.top : footer.top
        visible: root.newOpen
        clip: true

        Keys.onEscapePressed: root.closeNewForm()

        // The content scrolls when the panel is low or the font large, so that
        // Create is never cut off or covered by the hint; the control that
        // gets the keyboard is brought into view.
        Flickable {
            id: newScroll

            objectName: "sessionsNewScroll"
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.top: parent.top
            anchors.bottom: newRule.top
            contentWidth: width
            contentHeight: newContent.height
            boundsBehavior: Flickable.StopAtBounds
            interactive: contentHeight > height
            clip: true
            ScrollBar.vertical: ScrollBar {}

            // Scrolls by the least that puts the control inside the view, with
            // room for the ring of its focus. A control outside the content
            // (another panel's) is left alone.
            function reveal(item) {
                let owner = item;
                while (owner && owner !== newContent) {
                    owner = owner.parent;
                }
                if (!owner) {
                    return;
                }
                const margin = 6;
                const top = item.mapToItem(newContent, 0, 0).y - margin;
                const bottom = top + item.height + 2 * margin;
                if (top < contentY) {
                    contentY = Math.max(0, top);
                } else if (bottom > contentY + height) {
                    contentY = Math.max(0, Math.min(contentHeight - height, bottom - height));
                }
            }

            Item {
                id: newContent

                width: newScroll.width
                height: newFields.y + newFields.height + 20

                Column {
                    id: newFields

                    x: 20
                    y: 8
                    width: parent.width - 40
                    spacing: Roost.theme.space

                    Label {
                        color: Roost.theme.textSecondary
                        font: Roost.theme.withWeight(Roost.theme.metaFont, Font.DemiBold)
                        text: "Task"
                    }

                    RoostField {
                        id: newTaskField

                        objectName: "sessionsNewTask"
                        Accessible.name: "Task"
                        width: parent.width
                        text: root.draftTask
                        onTextEdited: root.draftTask = text
                        onAccepted: root.createFromForm()
                        KeyNavigation.tab: newNameField
                        KeyNavigation.backtab: newBack
                    }

                    Label {
                        topPadding: Roost.theme.space
                        color: Roost.theme.textSecondary
                        font: Roost.theme.withWeight(Roost.theme.metaFont, Font.DemiBold)
                        text: "Name"
                    }

                    RoostField {
                        id: newNameField

                        objectName: "sessionsNewName"
                        Accessible.name: "Name"
                        width: parent.width
                        placeholderText: "Named by the agent"
                        text: root.draftName
                        onTextEdited: root.draftName = text
                        onAccepted: root.createFromForm()
                        KeyNavigation.tab: newAgentBox
                        KeyNavigation.backtab: newTaskField
                    }

                    Label {
                        topPadding: Roost.theme.space
                        color: Roost.theme.textSecondary
                        font: Roost.theme.withWeight(Roost.theme.metaFont, Font.DemiBold)
                        text: "Agent"
                    }

                    RoostComboBox {
                        id: newAgentBox

                        objectName: "sessionsNewAgent"
                        Accessible.name: "Agent"
                        width: parent.width
                        model: root.agentChoices
                        currentIndex: root.draftAgentIndex()
                        displayText: root.newAgentsLoaded ? (root.newAgents.length === 0 ? "No agent can start a session" : currentText) : (root.newAgentsProblem !== "" ? "No agent list" : "")
                        // An agent that cannot list stays in the list, marked: the
                        // reason is under Create, and Create is off.
                        onActivated: index => {
                            root.draftAgent = root.newAgents[index];
                            root.newProblem = "";
                            sessionsList.newAgent = root.draftAgent;
                        }
                        KeyNavigation.tab: newModeBox
                        KeyNavigation.backtab: newNameField

                        // A list of the agents that is not loaded is asked again
                        // when the row opens.
                        Connections {
                            target: newAgentBox.popup

                            function onAboutToShow() {
                                if (!root.newAgentsLoaded) {
                                    root.askNewAgents();
                                }
                            }
                        }
                    }

                    Label {
                        topPadding: Roost.theme.space
                        visible: root.modesOf(root.draftAgent).length > 0
                        color: Roost.theme.textSecondary
                        font: Roost.theme.withWeight(Roost.theme.metaFont, Font.DemiBold)
                        text: "Mode"
                    }

                    // The permission mode of the new session. Only for an
                    // agent that has modes; the choice is kept per agent.
                    RoostComboBox {
                        id: newModeBox

                        objectName: "sessionsNewMode"
                        Accessible.name: "Mode"
                        width: parent.width
                        visible: root.modesOf(root.draftAgent).length > 0
                        model: root.modesOf(root.draftAgent).map(mode => mode.title)
                        // Reads `model` itself: a new model resets the index of
                        // a ComboBox to 0, and this runs again after it, so the
                        // result does not depend on which binding ran first.
                        // `modeFlags` takes the index from the same function.
                        currentIndex: model.length < 0 ? -1 : root.modeIndex(root.draftAgent)
                        onActivated: index => {
                            root.newProblem = "";
                            sessionsList.setNewMode(root.draftAgent, root.modesOf(root.draftAgent)[index].id);
                        }
                        KeyNavigation.tab: newDirectoryField
                        KeyNavigation.backtab: newAgentBox
                    }

                    Label {
                        topPadding: Roost.theme.space
                        color: Roost.theme.textSecondary
                        font: Roost.theme.withWeight(Roost.theme.metaFont, Font.DemiBold)
                        text: "Directory"
                    }

                    RoostField {
                        id: newDirectoryField

                        objectName: "sessionsNewDirectory"
                        Accessible.name: "Directory"
                        width: parent.width
                        text: root.draftDirectory
                        onTextEdited: {
                            root.draftDirectory = text;
                            root.newProblem = "";
                            root.favoriteAt = -1;
                            root.dirCandidates = [];
                            root.dirCandidatesTruncated = false;
                            root.dirAmbiguous = "";
                            root.suggestions = [];
                            root.suggestClosed = false;
                            root.tabPending = 0;
                            suggestTimer.restart();
                        }
                        onAccepted: root.createFromForm()
                        // Tab completes the path as bash does; with nothing to
                        // complete it moves on to Category. The arrows pick a
                        // favorite directory.
                        Keys.onPressed: event => {
                            const open = suggestPopup.visible;
                            const plainTab = event.key === Qt.Key_Tab && (event.modifiers & (Qt.ControlModifier | Qt.AltModifier | Qt.MetaModifier)) === 0;
                            if (open && (event.key === Qt.Key_Up || event.key === Qt.Key_Down)) {
                                suggestPopup.move(event.key === Qt.Key_Down ? 1 : -1);
                                event.accepted = true;
                            } else if (open && suggestPopup.currentIndex >= 0 && (event.key === Qt.Key_Return || event.key === Qt.Key_Enter || plainTab)) {
                                suggestPopup.pick();
                                event.accepted = true;
                            } else if (open && event.key === Qt.Key_Escape) {
                                root.suggestions = [];
                                root.suggestClosed = true;
                                event.accepted = true;
                            } else if (event.key === Qt.Key_Tab) {
                                // Plain Tab completes; with Ctrl, Alt or Meta it
                                // does nothing (and is not the window's focus walk).
                                if ((event.modifiers & (Qt.ControlModifier | Qt.AltModifier | Qt.MetaModifier)) === 0) {
                                    root.completeDirectory();
                                }
                                event.accepted = true;
                            } else if (event.key === Qt.Key_Up || event.key === Qt.Key_Down) {
                                root.pickFavorite(event.key === Qt.Key_Down ? 1 : -1);
                                event.accepted = true;
                            }
                        }
                        KeyNavigation.backtab: newModeBox

                        // Asks for the directories to suggest once the typing pauses.
                        Timer {
                            id: suggestTimer

                            objectName: "sessionsNewSuggestTimer"

                            interval: 150
                            onTriggered: {
                                if (root.newOpen && newDirectoryField.activeFocus && root.draftDirectory !== "") {
                                    sessionsList.completeDirectory(root.draftDirectory);
                                }
                            }
                        }

                        SuggestionPopup {
                            id: suggestPopup

                            objectName: "sessionsNewSuggestions"
                            parent: newDirectoryField
                            model: root.suggestions
                            visible: root.newOpen && newDirectoryField.activeFocus && root.suggestions.length > 0 && !root.suggestClosed && root.dirCandidates.length === 0 && !root.dirCandidatesTruncated
                            onPicked: text => {
                                root.setDirectory(text);
                                suggestTimer.restart();
                            }
                        }
                    }

                    // The directories that complete the typed component, after
                    // the second Tab; at most 20 are shown.
                    Column {
                        objectName: "sessionsNewCandidates"
                        width: parent.width
                        visible: root.dirCandidates.length > 0 || root.dirCandidatesTruncated

                        Repeater {
                            model: root.dirCandidates.slice(0, 20)

                            Label {
                                required property string modelData

                                width: parent.width
                                elide: Text.ElideMiddle
                                textFormat: Text.PlainText
                                color: Roost.theme.textSecondary
                                font: Roost.theme.metaFont
                                text: modelData + "/"
                            }
                        }

                        Label {
                            width: parent.width
                            visible: root.dirCandidates.length > 20 || root.dirCandidatesTruncated
                            color: Roost.theme.textMuted
                            font: Roost.theme.metaFont
                            text: root.dirCandidatesTruncated ? "and more: only the first 5000 entries are read" : "and " + (root.dirCandidates.length - 20) + " more"
                        }
                    }

                    // The favorite directories, picked with Up and Down in the
                    // field; one that no longer exists is greyed and skipped.
                    Column {
                        objectName: "sessionsNewFavorites"
                        width: parent.width
                        visible: sessionsList.favorites.length > 0

                        Repeater {
                            model: sessionsList.favorites

                            Label {
                                required property string modelData
                                required property int index
                                readonly property bool missing: root.favoriteExists[modelData] === false

                                objectName: "sessionsNewFavorite"
                                width: parent.width
                                elide: Text.ElideMiddle
                                textFormat: Text.PlainText
                                color: missing ? Roost.theme.textMuted : (index === root.favoriteAt ? Roost.theme.text : Roost.theme.textSecondary)
                                font: index === root.favoriteAt ? Roost.theme.withWeight(Roost.theme.metaFont, Font.DemiBold) : Roost.theme.metaFont
                                text: sessionsList.shownDirectory(modelData) + (missing ? " (missing)" : "")
                            }
                        }
                    }

                    Label {
                        topPadding: Roost.theme.space
                        color: Roost.theme.textSecondary
                        font: Roost.theme.withWeight(Roost.theme.metaFont, Font.DemiBold)
                        text: "Category"
                    }

                    RoostComboBox {
                        id: newCategoryBox

                        objectName: "sessionsNewCategory"
                        Accessible.name: "Category"
                        width: parent.width
                        model: root.categoryChoices
                        currentIndex: root.draftNewCategory ? root.categoryChoices.length - 1 : Math.max(0, root.categoryChoices.indexOf(root.draftCategory))
                        // An arrow on the closed box walks the entries and keeps the
                        // keyboard; the keyboard goes to the field of the name only
                        // when the entry is chosen in the list that the box opens
                        // (Enter on it, or a click).
                        onActivated: index => {
                            if (index === root.categoryChoices.length - 1) {
                                root.draftNewCategory = true;
                                if (popup.visible) {
                                    newCategoryName.forceActiveFocus();
                                }
                            } else {
                                root.draftNewCategory = false;
                                root.draftCategory = index === 0 ? "" : root.categoryChoices[index];
                            }
                        }
                        KeyNavigation.tab: newCategoryName.visible ? newCategoryName : newCreate
                        KeyNavigation.backtab: newDirectoryField
                    }

                    RoostField {
                        id: newCategoryName

                        objectName: "sessionsNewCategoryName"
                        Accessible.name: placeholderText
                        width: parent.width
                        visible: root.draftNewCategory
                        placeholderText: "Name of the category"
                        text: root.draftNewName
                        onTextEdited: root.draftNewName = text
                        onAccepted: root.createFromForm()
                        KeyNavigation.tab: newCreate
                        KeyNavigation.backtab: newCategoryBox
                    }

                    Item {
                        width: 1
                        height: 12
                    }

                    RoostButton {
                        id: newCreate

                        objectName: "sessionsNewCreate"
                        variant: "primary"
                        enabled: root.canCreate() && !root.newStarting
                        text: root.newStarting ? "Starting…" : "Create session"
                        onClicked: root.createFromForm()
                        KeyNavigation.tab: newBack
                        KeyNavigation.backtab: newCategoryName.visible ? newCategoryName : newCategoryBox
                    }

                    // Why the start failed; the draft is as it was.
                    Label {
                        id: newProblemLabel

                        objectName: "sessionsNewProblem"
                        textFormat: Text.PlainText
                        width: parent.width
                        visible: text !== ""
                        color: Roost.theme.error
                        font: Roost.theme.metaFont
                        wrapMode: Text.Wrap
                        text: root.agentProblem !== "" ? root.agentProblem : (root.newAgentsProblem !== "" ? root.newAgentsProblem : root.newProblem)
                        Accessible.role: Accessible.AlertMessage
                        Accessible.name: text
                        // The reason is under Create, off the keyboard: it is
                        // heard when it comes.
                        onTextChanged: shown => {
                            if (shown !== "") {
                                Accessible.announce(shown, Accessible.Assertive);
                            }
                        }
                    }
                }
            }
        }

        Connections {
            target: root.Window.window

            function onActiveFocusItemChanged() {
                // A row that has just appeared (Mode) is placed by the layout
                // of the column: place it before the view is scrolled to it.
                newFields.forceLayout();
                newScroll.reveal(root.Window.window.activeFocusItem);
            }
        }

        Rectangle {
            id: newRule

            anchors.left: parent.left
            anchors.right: parent.right
            anchors.bottom: newHint.top
            height: 1
            color: Roost.theme.line
        }

        Label {
            id: newHint

            objectName: "sessionsNewHint"
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.bottom: parent.bottom
            padding: Roost.theme.panelPadding
            leftPadding: 20
            color: Roost.theme.textMuted
            font: Roost.theme.metaFont
            elide: Text.ElideRight
            text: "Esc: back to the list"
        }
    }

    Label {
        objectName: "sessionsStatus"
        anchors.fill: list
        anchors.margins: 12
        visible: text !== "" && !root.newOpen
        color: Roost.theme.textMuted
        wrapMode: Text.Wrap
        horizontalAlignment: Text.AlignHCenter
        verticalAlignment: Text.AlignVCenter
        text: {
            if (!Roost.sessions.loaded || !sessionsList.ready) {
                return "Loading sessions…";
            }
            // With an agent that did not answer, an empty list is not "No
            // sessions": the text below says why.
            const none = list.count === 0 && Roost.sessions.unavailable.length === 0;
            return none ? "No sessions." : "";
        }
    }

    // An agent whose adapter did not answer with a list: the status above does
    // not say "No sessions." while there is such an agent, so a missing
    // `claude` does not look like an empty list.
    Label {
        id: unavailable

        objectName: "sessionsUnavailable"
        textFormat: Text.PlainText
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: footer.top
        anchors.margins: Roost.theme.panelPadding
        visible: text !== ""
        color: Roost.theme.warning
        font: Roost.theme.metaFont
        wrapMode: Text.Wrap
        text: Roost.sessions.unavailable.map(entry => entry.agent + ": " + entry.reason).join("\n")
        // An agent that went missing is heard when it does; the ones missing
        // when the panel was made are not news.
        property bool announcing: false

        Accessible.role: Accessible.AlertMessage
        Accessible.name: text
        Component.onCompleted: announcing = true
        onTextChanged: shown => {
            if (announcing && shown !== "") {
                Accessible.announce(shown, Accessible.Assertive);
            }
        }
    }

    // The footer: one area under the list, lines one over the other, each only
    // as high as its text and none when it has no text. Its lines keep their
    // places: the problem of the store; the prompt; the notice of a command;
    // the failure of a command.
    Column {
        id: footer

        objectName: "footer"
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        spacing: 2

        // A list that cannot be written says why, what is lost and what
        // holds; the list itself works.
        Label {
            objectName: "sessionsProblem"
            width: parent.width
            leftPadding: Roost.theme.panelPadding
            rightPadding: Roost.theme.panelPadding
            bottomPadding: Roost.theme.spaceSmall
            visible: text !== ""
            color: sessionsList.readOnly ? Roost.theme.error : Roost.theme.warning
            font: Roost.theme.metaFont
            wrapMode: Text.Wrap
            textFormat: Text.PlainText
            text: root.storeProblemText(sessionsList.problem, sessionsList.readOnly)
            // Heard when the problem comes; one the panel was made with is
            // not news.
            property bool announcing: false

            Accessible.role: Accessible.AlertMessage
            Accessible.name: text
            Component.onCompleted: announcing = true
            onTextChanged: shown => {
                if (announcing && shown !== "") {
                    Accessible.announce(shown, Accessible.Assertive);
                }
            }
        }

        // The prompt, one for the whole footer: the category and the name of a
        // session. Enter submits, Esc cancels; the text is typed as it is, not through
        // bindingKey, so that any layout types its letters.
        Column {
            objectName: "sessionsPrompt"
            width: parent.width
            visible: root.promptKind === "category"
            bottomPadding: Roost.theme.spaceSmall

            Item {
                width: parent.width
                // The field of the style, or the text and its paddings when that is more; and the margin below.
                height: Math.max(Roost.theme.fieldHeight, promptLabel.implicitHeight + 16) + 4

                // The frame of a field of a form (as RoostField): the hairline
                // of `line`, which the ring of the focus replaces while the
                // prompt has the keyboard.
                Rectangle {
                    objectName: "sessionsPromptFrame"
                    anchors.fill: parent
                    anchors.leftMargin: Roost.theme.panelPadding
                    anchors.rightMargin: Roost.theme.panelPadding
                    anchors.bottomMargin: Roost.theme.spaceSmall
                    radius: Roost.theme.radiusControl
                    color: Roost.theme.inputBackground
                    border.width: promptInput.activeFocus ? Roost.theme.cursorRingWidth : 1
                    border.color: promptInput.activeFocus ? Roost.theme.focus : Roost.theme.controlBorder
                }

                Label {
                    id: promptLabel

                    objectName: "sessionsPromptLabel"
                    anchors.left: parent.left
                    anchors.leftMargin: Roost.theme.panelPadding + 12
                    anchors.verticalCenter: parent.verticalCenter
                    anchors.verticalCenterOffset: -2
                    color: Roost.theme.textSecondary
                    font: Roost.theme.rowFont
                    text: "Category:"
                }

                TextInput {
                    id: promptInput

                    objectName: "sessionsPromptInput"
                    Accessible.name: promptLabel.text
                    anchors.left: promptLabel.right
                    anchors.leftMargin: Roost.theme.space
                    anchors.right: parent.right
                    anchors.rightMargin: Roost.theme.panelPadding + 12
                    anchors.verticalCenter: parent.verticalCenter
                    anchors.verticalCenterOffset: -2
                    clip: true
                    // A TextInput does not inherit the font of the window; the
                    // label beside it does.
                    font: promptLabel.font
                    color: root.textColor
                    selectionColor: Roost.theme.selection
                    selectByMouse: true
                    onAccepted: root.submitPrompt(text)
                    // A tap on the list takes the keyboard away: the prompt is
                    // dropped. Not when the whole window lost the focus.
                    onActiveFocusChanged: {
                        if (!activeFocus && root.promptKind === "category" && Window.active) {
                            root.cancelPrompt();
                        }
                    }

                    Keys.onEscapePressed: root.cancelPrompt()
                    // Tab does not leave the field: it would take the
                    // keyboard to the list and drop what was typed.
                    Keys.onTabPressed: event => event.accepted = true
                    Keys.onBacktabPressed: event => event.accepted = true
                    // A digit 1-9 in an empty category field (of `c`) picks the
                    // category with that number.
                    Keys.onPressed: event => {
                        const index = event.key - Qt.Key_1;
                        const plain = (event.modifiers & ~Qt.KeypadModifier) === Qt.NoModifier;
                        if (root.promptPicksCategory && text === "" && plain && index >= 0 && index < 9 && index < sessionsList.knownCategories.length) {
                            root.submitPrompt(sessionsList.knownCategories[index]);
                            event.accepted = true;
                        }
                    }
                }
            }

            // The categories the digits pick.
            Label {
                objectName: "sessionsPromptHint"
                width: parent.width
                leftPadding: Roost.theme.panelPadding
                rightPadding: Roost.theme.panelPadding
                visible: root.promptPicksCategory && promptInput.text === "" && sessionsList.knownCategories.length > 0
                color: Roost.theme.textMuted
                font: Roost.theme.metaFont
                elide: Text.ElideRight
                text: sessionsList.knownCategories.slice(0, 9).map((name, i) => (i + 1) + " " + name).join("   ")
            }
        }

        // The outcome of a command, for `noticeMs`.
        Label {
            objectName: "sessionsNotice"
            textFormat: Text.PlainText
            width: parent.width
            leftPadding: Roost.theme.panelPadding
            rightPadding: Roost.theme.panelPadding
            bottomPadding: Roost.theme.spaceSmall
            visible: root.notice !== ""
            color: Roost.theme.textSecondary
            font: Roost.theme.metaFont
            wrapMode: Text.Wrap
            text: root.notice
            Accessible.role: Accessible.StaticText
            Accessible.name: text
        }

        // The failure of a command: stays until the next command or Esc.
        Label {
            objectName: "sessionsError"
            textFormat: Text.PlainText
            width: parent.width
            leftPadding: Roost.theme.panelPadding
            rightPadding: Roost.theme.panelPadding
            bottomPadding: Roost.theme.spaceSmall
            visible: root.noticeError !== ""
            color: Roost.theme.error
            font: Roost.theme.metaFont
            wrapMode: Text.Wrap
            text: root.noticeError
            Accessible.role: Accessible.AlertMessage
            Accessible.name: text
        }
    }

    // A group of the help: its title and the lines with the keys of the table.
    component HelpGroup: Label {
        property var group

        width: parent.width
        color: root.textColor
        wrapMode: Text.Wrap
        text: root.helpText(group)
    }

    // The keys that work, over the list: Esc closes it.
    Rectangle {
        objectName: "sessionsHelp"
        anchors.fill: parent
        visible: root.helpOpen
        color: Roost.theme.overlayBackground

        TapHandler {
            onTapped: root.helpOpen = false
        }

        Column {
            anchors.fill: parent
            anchors.margins: 12
            spacing: Roost.theme.panelGap

            Label {
                objectName: "helpHeading"
                color: root.textColor
                font: Roost.theme.groupFont
                text: "Keyboard shortcuts"
            }

            // One label per group; the keys in it are the table's (helpText).
            // Not a Repeater: the labels of a Repeater are not children of the
            // help in the tree of objects, where the tests read its texts.
            HelpGroup {
                group: root.helpGroups[0]
            }

            HelpGroup {
                group: root.helpGroups[1]
            }

            HelpGroup {
                group: root.helpGroups[2]
            }

            HelpGroup {
                group: root.helpGroups[3]
            }
        }
    }
}
