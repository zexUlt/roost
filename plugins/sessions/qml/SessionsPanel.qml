import QtQuick
import QtQuick.Controls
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
// head shows the title (Sessions, or Archive), the button "+ New", the search
// field and the tabs with their counts.
//
// The letters of the list are commands (plugin.json of `sessions` and of
// `claude`, `when: "sessions.list"`), so that the keymap table owns the keys,
// the palette and the Keys page show them, and keymap.json moves them. The
// window runs the `sessions.*` ones (LayoutView.qml, listCommand, which calls
// the function of the same name here); this panel runs the commands of the
// agent (`<agent>.remove`, `.respawn`, `.respawnAll`: agentCommand) for a key
// of the list or the palette. The help overlay (?) reads the keys from the
// table. Only Up, Down, Enter, Esc and n are the panel's own keys: n opens the
// prompt in the footer for the task and the category of a new session; c and
// e open it for the category and the name of the session under the cursor. The
// key / moves the keyboard to the search field (Esc clears the query, Enter or
// Down keeps it and returns to the list). "+ New" opens the form of a new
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

    // The narrowest the window may make the list: the width its rows and head
    // are laid out for (the shell reads it, and `<` stops at it too).
    readonly property int minimumWidth: 200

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

    // The agent respawned a session that is open here (r, R): the shell may
    // reopen it in the terminal once its old attach has ended. `session` is
    // {agent, id}.
    signal respawned(var session)

    // The help overlay is open: it takes every key until `?` or Esc closes it.
    property bool helpOpen: false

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

    // The prompt of the footer: "category", "rename", "task", "newDirectory"
    // and "newCategory" (the three steps of n), or "" when there is none. The session
    // a category or a name is for is taken when the prompt opens (`promptRef`),
    // and the agent, the directory and the task of a new one are (`promptNew`),
    // whatever the cursor and the polls do while the user types.
    property string promptKind: ""
    property var promptRef: null
    property var promptNew: null
    // The start of n: while it runs Enter does nothing; a failure returns the
    // prompt to the task, kept, with `promptProblem`. `promptStart` numbers it,
    // as `newStart` does.
    property bool promptStarting: false
    property string promptProblem: ""
    property int promptStart: 0
    readonly property var promptLabels: ({
            "category": "Category:",
            "rename": "Name:",
            "task": "Task:",
            "newDirectory": "Directory:",
            "newCategory": "Category:"
        })
    // The field takes a known category by its digit.
    readonly property bool promptPicksCategory: promptKind === "category" || promptKind === "newCategory"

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
    // `trustAsk` is null or {trust, from, start, category, name, task, cwd}:
    // `trust` is the data of the refusal ({agent, cwd, home, pending}), `from`
    // is "form" or "prompt", `start` numbers the prompt's start, the rest is
    // the draft.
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

    // The refusal comes to the dialog; the form and the prompt wait behind it.
    function askTrust(ask) {
        trustAsk = ask;
        trustShown = ask;
        trustDialog.open();
    }

    // Cancel and Esc: the start is dropped and the draft stays where the user
    // typed it, the form with the keyboard on its task, the prompt back on the
    // task, as after a failure.
    function declineTrust() {
        const ask = trustAsk;
        trustAsk = null;
        if (ask === null) {
            return;
        }
        if (ask.from === "form") {
            if (newOpen) {
                newTaskField.forceActiveFocus();
            }
        } else if (ask.start === promptStart) {
            promptNew = {
                "agent": ask.trust.agent,
                "cwd": ask.cwd,
                "category": ask.category,
                "task": ask.task
            };
            openPrompt("task", null, ask.task);
        }
    }

    // "Trust in terminal": the form or the prompt ends, as after a start that
    // worked, and the terminal view opens the pending start, which runs the
    // same command in its directory. The terminal has the keyboard, as after
    // Enter on a session. Not through sessions.open: it wants a listed session.
    function acceptTrust() {
        const ask = trustAsk;
        trustAsk = null;
        if (ask === null) {
            return;
        }
        if (ask.from === "form") {
            closeNewForm(false);
        } else if (ask.start === promptStart) {
            closePrompt();
        }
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

    // z and p act on the category of the cursor: of the session under it, or of
    // the folded header it is on; with `ref`, a session of another panel (the
    // terminal that shows it), on its category. "" is the uncategorized, so the
    // absence of a category is null, not falsy.
    function foldCursorCategory(ref) {
        const category = ref ? categoryOf(ref) : sessionsList.cursorCategory;
        if (category !== null) {
            sessionsList.toggleFold(category);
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
        list.forceActiveFocus();
    }

    // The title of the row under the cursor, as the list shows it. Read from
    // the model: the delegate of the row may not exist yet. The title is the
    // fifth role of sessionsList from Qt.UserRole (kind, key, agent, id,
    // title); a header has none.
    function cursorTitle() {
        const row = sessionsList.cursorRow;
        if (row < 0) {
            return "";
        }
        return sessionsList.data(sessionsList.index(row, 0), Qt.UserRole + 4) ?? "";
    }

    // The form of a new session ("+ New"), shown in place of the list. Its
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
    // default of n; checked when Create is pressed.
    property string draftDirectory: ""
    // The agent of the session under the cursor when the form opens, as n
    // takes it: the default of `draftAgent`. The directory of the cursor goes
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

    // The keyboard goes to the search field, with its query to edit.
    function focusSearch() {
        searchInput.forceActiveFocus();
        searchInput.cursorPosition = searchInput.text.length;
    }

    // Esc in the field: the query goes, the list has the keyboard.
    function clearSearch() {
        sessionsList.query = "";
        list.forceActiveFocus();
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
            list.forceActiveFocus();
        } else {
            list.focus = true;
        }
    }

    function canCreate() {
        return newAgentsLoaded && agentProblem === "" && draftTask.trim() !== "" && (!draftNewCategory || draftNewName.trim() !== "");
    }

    // Create: the session starts as n starts it, with the task as its first
    // message. A name, when there is one, becomes its title; without one the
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
                    "from": "form",
                    "start": 0,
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
        }, true);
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
        promptStarting = false;
        promptStart++;
        promptProblem = "";
        promptInput.text = text;
        promptInput.cursorPosition = text.length;
        promptInput.forceActiveFocus();
    }

    // The prompt ends; the keyboard stays where it is.
    function resetPrompt() {
        promptKind = "";
        promptRef = null;
        promptNew = null;
        promptStarting = false;
        promptProblem = "";
        promptStart++;
        promptInput.text = "";
    }

    function closePrompt() {
        resetPrompt();
        list.forceActiveFocus();
    }

    // Enter: the category or the name goes to the model. In n the task goes on
    // to the directory, the directory (checked: `checkDirectory`) to the
    // category, and the category starts the session: the prompt stays until
    // the agent answers, and on a failure it goes back to the task, kept, with
    // the reason. A directory that cannot be entered keeps the prompt on the
    // directory with the reason.
    function submitPrompt() {
        if (promptStarting) {
            return;
        }
        const ref = promptRef;
        const text = promptInput.text;
        const kind = promptKind;
        if (kind === "task") {
            const task = text.trim();
            // An empty task is not sent.
            if (task !== "") {
                promptNew = {
                    "agent": promptNew.agent,
                    "cwd": promptNew.cwd,
                    "category": promptNew.category,
                    "task": task
                };
                openPrompt("newDirectory", null, sessionsList.shownDirectory(promptNew.cwd));
            }
            return;
        }
        if (kind === "newDirectory") {
            const directory = sessionsList.checkDirectory(text);
            if (directory.problem !== "") {
                promptProblem = directory.problem;
                return;
            }
            promptNew = {
                "agent": promptNew.agent,
                "cwd": directory.path,
                "category": promptNew.category,
                "task": promptNew.task
            };
            openPrompt("newCategory", null, promptNew.category);
            return;
        }
        if (kind === "newCategory") {
            startFromPrompt(text.trim());
            return;
        }
        closePrompt();
        if (kind === "category") {
            sessionsList.setCategory(ref, text.trim());
        } else if (kind === "rename") {
            sessionsList.rename(ref, text);
        }
    }

    function startFromPrompt(category) {
        const started = promptNew;
        const start = ++promptStart;
        promptStarting = true;
        promptProblem = "";
        startSession(started.agent, started.cwd, started.task, category, "", (problem, trust) => {
            if (start !== promptStart) {
                // Cancelled meanwhile: the prompt is not waiting for this.
                if (problem !== "") {
                    showError(problem);
                }
                return;
            }
            if (trust !== null) {
                askTrust({
                    "trust": trust,
                    "from": "prompt",
                    "start": start,
                    "category": category,
                    "name": "",
                    "task": started.task,
                    "cwd": started.cwd
                });
                return;
            }
            if (problem === "") {
                closePrompt();
                return;
            }
            // The task and the category come back as typed.
            promptNew = {
                "agent": started.agent,
                "cwd": started.cwd,
                "category": category,
                "task": started.task
            };
            openPrompt("task", null, started.task);
            promptProblem = problem;
        });
    }

    // Esc: nothing changes.
    function cancelPrompt() {
        closePrompt();
    }

    // c and e: the prompt for the session under the cursor, or for `target`
    // (the session of the terminal that asked); on a header there is no
    // session and nothing happens.
    function openSessionPrompt(kind, target) {
        const ref = target ?? sessionsList.cursorSession;
        if (ref === null) {
            return;
        }
        dismissError();
        if (kind === "category") {
            openPrompt(kind, ref, (target ? categoryOf(ref) : sessionsList.cursorCategory) ?? "");
        } else {
            openPrompt(kind, ref, target ? titleOf(ref) : cursorTitle());
        }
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
            // The help takes every key, `?` closes it.
            helpOpen = false;
            return "";
        }
        if (newOpen || helpOpen) {
            return "";
        }
        const needsSession = ["pinCategory", "foldCategory", "setCategory", "rename", "archive"].includes(name);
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
        case "toggleArchive":
            sessionsList.viewArchive = !sessionsList.viewArchive;
            break;
        case "toggleCompact":
            sessionsList.compact = !sessionsList.compact;
            break;
        case "search":
            focusSearch();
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
            foldCursorCategory(session);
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
        default:
            return "the list has no command " + name;
        }
        return "";
    }

    // The key of a new session, n, matched as the keys of the commands were
    // before they became commands of the plugin (the keys of the list are in
    // its manifest, design.md §16): the letter by Roost.bindingKey(event) and
    // Shift, no Ctrl, Alt or Meta. A key held down does not ask again. Whether
    // the key was taken.
    function commandKey(event, key) {
        if ((event.modifiers & ~(Qt.ShiftModifier | Qt.KeypadModifier)) !== 0) {
            return false;
        }
        const shift = (event.modifiers & Qt.ShiftModifier) !== 0;
        const act = !event.isAutoRepeat;
        if (key === Qt.Key_N) {
            if (shift) {
                return false;
            }
            if (act) {
                openNewSessionPrompt();
            }
            return true;
        }
        return false;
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
    // log, one line each, so that a faded one can be found there.
    function showNotice(text) {
        console.info("sessions: " + text);
        notice = text;
        noticeTimer.restart();
    }

    // The failure of a command: stays until the next command that applies to
    // its row, or Esc. The outcome line is not touched (the outcome of another
    // command may be on it); only `waiting`, the line this command put there
    // while it ran ("Deleting…"), goes with it.
    function showError(text, waiting) {
        console.warn("sessions: " + text);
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

    // The agent's commands the keys of the list are bound to (d, r, R: the
    // manifest of the agent has `<agent>.remove`, `.respawn`, `.respawnAll`
    // with `when: "sessions.list"`). The list takes them when it has the
    // keyboard and the run comes from the person at the list: a key bound for
    // `sessions.list` or the palette (`Roost.commands.origin`). Then it acts on
    // the row under the cursor and asks in the dialog of the list. Otherwise
    // it declines, and the command goes to the next registrant, then to
    // roostd: without the keyboard in the list (a terminal that has it answers
    // for its own session, TerminalPanel.qml), with `args`, for a key of the
    // window (Cmd+R over a list does nothing) and for the run of the list
    // itself after the answer of the dialog. A form or the help over the list:
    // the key is taken and nothing is asked. Registered for every agent that
    // offers the command, and again when the plugins change; nothing to
    // unregister.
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
            const commands = new Set();
            for (const plugin of result.plugins) {
                for (const command of (plugin.contributes ?? {}).commands ?? []) {
                    commands.add(command.id);
                }
            }
            for (const plugin of result.plugins) {
                for (const agent of (plugin.contributes ?? {}).agents ?? []) {
                    for (const verb of agentVerbs) {
                        const id = agent.id + "." + verb;
                        if (commands.has(id) && !agentCommandIds[id]) {
                            agentCommandIds[id] = true;
                            Roost.commands.registerCommand(id, args => agentCommand(verb, args));
                        }
                    }
                }
            }
        });
    }

    function agentCommand(verb, args) {
        const origin = Roost.commands.origin;
        if ((args !== undefined && args !== null) || !activeFocus || (origin !== "palette" && origin !== "key:sessions.list")) {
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

    onHelpOpenChanged: {
        if (helpOpen) {
            loadHelpKeys();
        }
    }

    // The lines of the help by group: `commands` are the ids whose keys are
    // shown (`anyWhen`: the keys without a panel too, those of the window),
    // `extra` are keys that are no commands, `text` says what they do.
    readonly property var helpGroups: [
        {
            "title": "Move",
            "lines": [
                {
                    "extra": ["↑", "↓"],
                    "commands": ["sessions.next", "sessions.previous"],
                    "text": "move the cursor"
                },
                {
                    "extra": ["Enter"],
                    "commands": [],
                    "text": "open the session, unfold a folded category"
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
                    "commands": ["sessions.unfoldAll"],
                    "text": "unfold all"
                },
                {
                    "commands": ["sessions.pinCategory"],
                    "text": "pin the category under the cursor"
                },
                {
                    "commands": ["sessions.search"],
                    "text": "search field, live (Enter or Down keeps the query, Esc clears it)"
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
                    "text": "delete the session under the cursor (asks in a dialog)"
                },
                {
                    "commands": ["sessions.archive"],
                    "text": "archive it, and stop it if the agent can (asks only for the stop); in the archive: restore it"
                },
                {
                    "commands": ["claude.respawn"],
                    "text": "respawn it (asks in a dialog)"
                },
                {
                    "commands": ["claude.respawnAll"],
                    "text": "respawn all sessions (asks in a dialog)"
                },
                {
                    "extra": ["N"],
                    "commands": [],
                    "text": "new session: Task, then Category"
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
            if (keys.length > 0) {
                lines.push(keys.join(" ") + "   " + line.text);
            }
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

    // x archives a row in Roost and stops it if the adapter can do that. An
    // archive that stops nothing can be undone (x in the archive view), so it
    // asks nothing; one that stops the agent cuts its turn and asks. In the
    // archive view it restores the row at once. `target`, when given, is the
    // session to archive instead of the one under the cursor.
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
                "text": "The session goes to the Archive and its agent is stopped; a turn that is running is cut off. x in the Archive brings the row back.",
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
            showNotice("\"" + title + "\" archived · x in Archive restores");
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
            runCommand(agent, "respawnAll", undefined, error => {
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

    // n opens the prompt immediately and keeps the cursor's directory and
    // category, the directory as the default of its step. The agent is chosen
    // when the completed prompt is submitted.
    function openNewSessionPrompt() {
        dismissError();
        const base = newSessionBase();
        promptNew = {
            "agent": base.agent,
            "cwd": base.cwd,
            "category": base.category,
            "task": ""
        };
        openPrompt("task", null, "");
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
    function startSession(preferredAgent, cwd, task, category, title, done, exact = false) {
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
                "prompt": task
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

    // `Roost.commands` is null in a window that has no API (some tests).
    Component.onCompleted: {
        if (Roost.commands !== null) {
            Roost.commands.registerCommand("sessions.open", args => openSession(args));
        }
        registerAgentCommands();
        loadHelpKeys();
        if (Roost.connected) {
            readStore();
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
        }

        function onConnectedChanged() {
            if (Roost.connected) {
                if (root.newOpen && !root.newAgentsLoaded) {
                    root.askNewAgents();
                }
                root.readStore();
                root.loadHelpKeys();
            } else {
                root.storeGeneration++;
                sessionsList.storeLost();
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

    Rectangle {
        objectName: "sessionsBackground"
        anchors.fill: parent
        // The corners of the card the panel sits in.
        radius: Roost.theme.radiusCard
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
    // shell's ConfirmDialog (src/roost/ConfirmDialog.qml) with the panel's
    // controls, as PanelButton copies FormButton: a plugin does not import
    // Roost.Shell. Esc and Cancel decline; the main button runs the same start
    // in the terminal view. The keyboard starts on Cancel.
    Dialog {
        id: trustDialog

        objectName: "sessionsTrustDialog"
        modal: true
        width: 420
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
            font: Roost.theme.headingFont
            elide: Text.ElideRight
            padding: Roost.theme.panelPadding
            bottomPadding: 0
        }

        onAboutToShow: trustCancel.forceActiveFocus()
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
            spacing: 8
            background: null

            PanelButton {
                objectName: "sessionsTrustButton"
                text: "Trust in terminal"
                primary: true
                DialogButtonBox.buttonRole: DialogButtonBox.AcceptRole
                onClicked: {
                    root.acceptTrust();
                    trustDialog.close();
                }
            }

            PanelButton {
                id: trustCancel

                objectName: "sessionsTrustCancel"
                text: "Cancel"
                DialogButtonBox.buttonRole: DialogButtonBox.RejectRole
                onClicked: trustDialog.close()
            }
        }
    }

    // The question of a command that cannot be taken back (d, r, R, x with a
    // stop): a copy of the shell's ConfirmDialog (src/roost/ConfirmDialog.qml)
    // with the panel's controls, like `trustDialog`. The main button is the
    // verb of the command, Esc and Cancel decline, and the keyboard starts on
    // Cancel, so that a key pressed by mistake does not run the command. On
    // close the keyboard returns to where it was.
    Dialog {
        id: questionDialog

        objectName: "sessionsQuestionDialog"
        modal: true
        width: 420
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
            font: Roost.theme.headingFont
            textFormat: Text.PlainText
            elide: Text.ElideRight
            padding: Roost.theme.panelPadding
            bottomPadding: 0
        }

        // The item that had the keyboard before the dialog took it.
        property Item keyboardBefore: null

        onAboutToShow: {
            keyboardBefore = root.Window.window ? root.Window.window.activeFocusItem : null;
            questionCancel.forceActiveFocus();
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
                list.forceActiveFocus();
            }
        }

        contentItem: Label {
            objectName: "sessionsQuestionText"
            textFormat: Text.PlainText
            wrapMode: Text.Wrap
            text: root.questionShown === null ? "" : root.questionShown.text
        }

        footer: DialogButtonBox {
            padding: Roost.theme.panelPadding
            topPadding: 0
            spacing: 8
            background: null

            PanelButton {
                objectName: "sessionsQuestionButton"
                text: root.questionShown === null ? "" : root.questionShown.button
                primary: true
                DialogButtonBox.buttonRole: DialogButtonBox.AcceptRole
                onClicked: {
                    const asked = root.question;
                    root.question = null;
                    questionDialog.close();
                    if (asked !== null) {
                        root.runConfirmed(asked);
                    }
                }
            }

            PanelButton {
                id: questionCancel

                objectName: "sessionsQuestionCancel"
                text: "Cancel"
                DialogButtonBox.buttonRole: DialogButtonBox.RejectRole
                onClicked: questionDialog.close()
            }
        }
    }

    // The controls of the panel, in the light style (design.md §18).
    // The plugin does not import them from the shell: they follow the same
    // tokens and sizes as FormButton, FormField and FormComboBox of the shell.
    component PanelButton: Button {
        id: control

        // The main button: the accepting one.
        property bool primary: false

        // At least 34, higher with the font.
        implicitHeight: Math.max(34, implicitContentHeight + topPadding + bottomPadding)
        leftPadding: 12
        rightPadding: 12
        font: Roost.theme.rowFont

        Keys.onReturnPressed: {
            if (control.enabled) {
                control.clicked();
            }
        }
        Keys.onEnterPressed: {
            if (control.enabled) {
                control.clicked();
            }
        }

        contentItem: Text {
            text: control.text
            font: control.font
            elide: Text.ElideRight
            horizontalAlignment: Text.AlignHCenter
            verticalAlignment: Text.AlignVCenter
            color: !control.enabled ? Roost.theme.textMuted : control.primary ? Roost.theme.primaryText : control.hovered ? Roost.theme.text : Roost.theme.textSecondary
        }

        background: Rectangle {
            implicitWidth: 64
            radius: Roost.theme.radiusControl
            color: !control.enabled ? Roost.theme.controlBackground : control.primary ? (control.hovered || control.down ? Roost.theme.primaryHover : Roost.theme.primary) : (control.hovered || control.down ? Roost.theme.hoverBackground : Roost.theme.surface)
            border.width: 1
            border.color: control.primary && control.enabled ? color : Roost.theme.line

            // The ring of the focus, outside with a gap of 2 px.
            Rectangle {
                anchors.fill: parent
                anchors.margins: -(2 + Roost.theme.cursorRingWidth)
                visible: control.visualFocus
                radius: Roost.theme.radiusControl + 2 + Roost.theme.cursorRingWidth
                color: "transparent"
                border.width: Roost.theme.cursorRingWidth
                border.color: Roost.theme.focus
            }
        }
    }

    // The link back to the list: text only, the ring of the focus around it.
    component PanelLink: Button {
        id: link

        implicitHeight: Math.max(28, implicitContentHeight + topPadding + bottomPadding)
        leftPadding: 4
        rightPadding: 4
        font: Roost.theme.rowFont

        Keys.onReturnPressed: link.clicked()
        Keys.onEnterPressed: link.clicked()

        contentItem: Text {
            text: link.text
            font: link.font
            verticalAlignment: Text.AlignVCenter
            color: link.hovered ? Roost.theme.text : Roost.theme.textSecondary
        }

        background: Rectangle {
            radius: Roost.theme.radiusSmall
            color: "transparent"
            border.width: link.visualFocus ? Roost.theme.cursorRingWidth : 0
            border.color: Roost.theme.focus
        }
    }

    component PanelField: TextField {
        implicitHeight: Math.max(38, contentHeight + topPadding + bottomPadding)
        leftPadding: 12
        rightPadding: 12
        font: Roost.theme.uiFont
        color: Roost.theme.text
        placeholderTextColor: Roost.theme.textMuted
        selectionColor: Roost.theme.selection
        selectedTextColor: Roost.theme.textStrong

        background: Rectangle {
            radius: Roost.theme.radiusControl
            color: Roost.theme.inputBackground
            border.width: parent.activeFocus ? Roost.theme.cursorRingWidth : 1
            border.color: parent.activeFocus ? Roost.theme.focus : Roost.theme.line
        }
    }

    component PanelComboBox: ComboBox {
        id: combo

        implicitHeight: Math.max(38, implicitContentHeight + topPadding + bottomPadding)
        leftPadding: 12
        font: Roost.theme.uiFont

        delegate: ItemDelegate {
            required property int index

            width: ListView.view ? ListView.view.width : combo.width
            implicitHeight: Math.max(34, implicitContentHeight + topPadding + bottomPadding)
            leftPadding: 12
            highlighted: combo.highlightedIndex === index
            font: Roost.theme.rowFont
            text: combo.textAt(index)

            contentItem: Text {
                text: parent.text
                font: parent.font
                elide: Text.ElideRight
                verticalAlignment: Text.AlignVCenter
                color: Roost.theme.text
            }

            background: Rectangle {
                radius: Roost.theme.radiusControl
                color: parent.highlighted ? Roost.theme.hoverBackground : "transparent"
            }
        }

        background: Rectangle {
            radius: Roost.theme.radiusControl
            color: Roost.theme.inputBackground
            border.width: 1
            border.color: Roost.theme.line

            Rectangle {
                anchors.fill: parent
                anchors.margins: -(2 + Roost.theme.cursorRingWidth)
                visible: combo.visualFocus
                radius: Roost.theme.radiusControl + 2 + Roost.theme.cursorRingWidth
                color: "transparent"
                border.width: Roost.theme.cursorRingWidth
                border.color: Roost.theme.focus
            }
        }

        popup: Popup {
            y: combo.height + 2
            width: combo.width
            implicitHeight: Math.min(contentItem.implicitHeight + 2 * padding, 300)
            padding: 4

            contentItem: ListView {
                clip: true
                implicitHeight: contentHeight
                model: combo.popup.visible ? combo.delegateModel : null
                currentIndex: combo.highlightedIndex
                spacing: Roost.theme.rowGap
            }

            background: Rectangle {
                radius: Roost.theme.radiusControl
                color: Roost.theme.surface
                border.width: 1
                border.color: Roost.theme.line
            }
        }
    }

    // The head: the title and "+ New", the search field, and the filter chips
    // with the counts of the view.
    Column {
        id: head

        objectName: "sessionsHead"
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        visible: !root.newOpen
        // The rows are cut at the panel edge, not drawn over its neighbour.
        clip: true

        // 76 high, or as high as the two lines with the padding above and below
        // when a large font of the interface needs more (as the head of the
        // terminal).
        Item {
            width: parent.width
            height: Math.max(76, titleColumn.height + 2 * Roost.theme.panelPadding)

            // The title, and under it the label of the keyboard while the
            // panel has it. The label keeps its place when it is not shown, so
            // that the title does not move.
            Column {
                id: titleColumn

                objectName: "sessionsTitleColumn"
                x: 20
                anchors.verticalCenter: parent.verticalCenter
                // The title takes what the button leaves.
                width: Math.min(Math.max(title.implicitWidth, inputLabel.implicitWidth), Math.max(0, newButton.x - 8 - x))
                spacing: 3

                Label {
                    id: title

                    objectName: "sessionsTitle"
                    width: parent.width
                    elide: Text.ElideRight
                    color: root.textColor
                    font: Roost.theme.titleFont
                    text: sessionsList.viewArchive ? "Archive" : "Sessions"
                }

                // "Input in list": a dot of `focus` and the words, 11 semibold,
                // only while the panel has the keyboard (its active focus: where
                // the keys go now; the ring of the card follows `lastFocused`
                // of the layout and stays while a popup has the keyboard), and
                // only if it fits left of "+ New": in a narrow list it goes, as
                // in the head of the terminal.
                Row {
                    id: inputLabel

                    objectName: "sessionsFocusLabel"
                    // Not `visible`: the title would move with it.
                    opacity: root.activeFocus && implicitWidth <= Math.max(0, newButton.x - 8 - titleColumn.x) ? 1 : 0
                    spacing: 6

                    Rectangle {
                        anchors.verticalCenter: parent.verticalCenter
                        width: 8
                        height: 8
                        radius: 4
                        color: Roost.theme.focus
                    }

                    Label {
                        objectName: "sessionsFocusLabelText"
                        font: Roost.theme.withWeight(Roost.theme.metaFont, Font.DemiBold)
                        color: Roost.theme.focus
                        text: "Input in list"
                    }
                }
            }

            PanelButton {
                id: newButton

                objectName: "sessionsNewButton"
                primary: true
                anchors.right: parent.right
                anchors.rightMargin: Roost.theme.panelPadding
                anchors.verticalCenter: parent.verticalCenter
                text: "+ New"
                onClicked: root.openNewForm()
            }
        }

        // The search field: a hairline of `line`, which the ring of the focus
        // replaces while the field has the keyboard.
        Item {
            width: parent.width
            height: 62

            Rectangle {
                objectName: "sessionsSearch"
                x: Roost.theme.panelPadding
                y: 4
                width: parent.width - 2 * Roost.theme.panelPadding
                height: 40
                radius: Roost.theme.radiusControl
                color: Roost.theme.controlBackground
                border.width: searchInput.activeFocus ? Roost.theme.cursorRingWidth : 1
                border.color: searchInput.activeFocus ? Roost.theme.focus : Roost.theme.line

                // A tap anywhere on the frame, the icon and the margins
                // included, gives the keyboard to the field. It lies under the
                // field, whose own line of text takes its taps itself (the
                // cursor goes where the tap is).
                MouseArea {
                    anchors.fill: parent
                    cursorShape: Qt.IBeamCursor
                    onClicked: root.focusSearch()
                }

                Label {
                    objectName: "sessionsSearchIcon"
                    x: 13
                    anchors.verticalCenter: parent.verticalCenter
                    font: Roost.theme.headingFont
                    color: Roost.theme.textMuted
                    text: "⌕"
                }

                Label {
                    objectName: "sessionsSearchPlaceholder"
                    x: 39
                    width: parent.width - x - 12
                    anchors.verticalCenter: parent.verticalCenter
                    visible: searchInput.text === "" && searchInput.preeditText === ""
                    elide: Text.ElideRight
                    color: Roost.theme.textMuted
                    font: Roost.theme.uiFont
                    text: "Search sessions"
                }

                // The query is the model's: the field shows it and every edit
                // sets it, so that the list follows at once. The text is typed
                // as it is, not through bindingKey, so that any layout types
                // its letters.
                TextInput {
                    id: searchInput

                    objectName: "sessionsSearchInput"
                    x: 39
                    width: parent.width - x - 12
                    anchors.verticalCenter: parent.verticalCenter
                    clip: true
                    // A TextInput does not inherit the font of the window.
                    font: Roost.theme.uiFont
                    color: root.textColor
                    selectionColor: Roost.theme.selection
                    selectedTextColor: Roost.theme.textStrong
                    selectByMouse: true
                    text: sessionsList.query

                    onTextEdited: sessionsList.query = text
                    // Enter and Down keep the query and give the list the
                    // keyboard; Esc drops the query first.
                    onAccepted: list.forceActiveFocus()
                    Keys.onDownPressed: list.forceActiveFocus()
                    Keys.onEscapePressed: root.clearSearch()
                    // Tab does not leave the field.
                    Keys.onTabPressed: event => event.accepted = true
                    Keys.onBacktabPressed: event => event.accepted = true
                }
            }
        }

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

                    // A filter chip; a tap on it selects the tab.
                    delegate: Label {
                        id: tab

                        required property var modelData
                        readonly property bool current: sessionsList.tab === modelData.name

                        objectName: "sessionsTab"
                        height: Math.max(32, implicitHeight)
                        // The text of a chip starts where the title does (20),
                        // and three chips with counts of two digits fit the
                        // panel of 200.
                        leftPadding: 4
                        rightPadding: 4
                        verticalAlignment: Text.AlignVCenter
                        color: current ? Roost.theme.focus : Roost.theme.textSecondary
                        font: current ? Roost.theme.withWeight(Roost.theme.metaFont, Font.DemiBold) : Roost.theme.metaFont
                        text: modelData.label + " " + (sessionsList.counts[modelData.name] ?? 0)
                        background: Rectangle {
                            radius: Roost.theme.radiusSmall
                            color: tab.current ? Roost.theme.selectedBackground : tabHover.hovered ? Roost.theme.hoverBackground : "transparent"
                        }

                        HoverHandler {
                            id: tabHover
                        }

                        TapHandler {
                            onTapped: {
                                sessionsList.tab = tab.modelData.name;
                                list.forceActiveFocus();
                            }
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
        anchors.topMargin: 8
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

        // The model owns the cursor: whatever the view does to its index
        // (rows inserted, removed) is put back.
        onCurrentIndexChanged: Qt.callLater(root.syncCursor)
        onCountChanged: Qt.callLater(root.syncCursor)

        // Up and Down. The letter keys of the list are commands of the plugin
        // (`sessions.next` on j and the rest, design.md §16): the window runs
        // them before the key gets here, and `listCommand` is their handler.
        // What is left here: n, and Esc. With the help open every key is
        // taken, and Esc closes it (`?` is the command `sessions.help`, which
        // closes it too).
        Keys.onPressed: event => {
            const key = Roost.bindingKey(event);
            const plain = event.modifiers === Qt.NoModifier;
            if (root.helpOpen) {
                // A held Esc closes it once, not through the keys behind.
                if (!event.isAutoRepeat && event.key === Qt.Key_Escape) {
                    root.helpOpen = false;
                }
                event.accepted = true;
            } else if (event.key === Qt.Key_Down) {
                sessionsList.move(1);
                event.accepted = true;
            } else if (event.key === Qt.Key_Up) {
                sessionsList.move(-1);
                event.accepted = true;
            } else if (event.key === Qt.Key_Escape && plain && sessionsList.query !== "") {
                // Esc drops the search the Enter of the prompt kept.
                sessionsList.query = "";
                event.accepted = true;
            } else if (event.key === Qt.Key_Escape && plain && root.noticeError !== "") {
                // Esc takes a failure of a command away.
                root.dismissError();
                event.accepted = true;
            } else if (root.commandKey(event, key)) {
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
            readonly property bool isUnread: !isHeader && model.unread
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
            readonly property real textPadding: 6
            readonly property real inset: Math.max(0, Math.min(15, (height - 12) / 2))

            width: ListView.view.width
            // A row is as high as its text needs and not lower than the row of
            // the style (`rowHeight`, a header 34): a large interface font
            // makes the row taller, not the next one overlap. In the compact
            // view a session row is as high as its text: the title alone, or
            // with the second line under the cursor.
            height: isHeader ? Math.max(34, headerText.implicitHeight + 8) : sessionsList.compact ? lines.implicitHeight + 2 * textPadding : Math.max(Roost.theme.rowHeight, lines.implicitHeight + 2 * textPadding)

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
                objectName: "rowBackground"
                anchors.fill: parent
                radius: Roost.theme.radiusControl
                color: row.isOpen ? Roost.theme.selectedBackground : row.isCursor ? (list.activeFocus ? Roost.theme.cursorFocused : Roost.theme.cursorUnfocused) : rowHover.hovered && !row.isHeader ? Roost.theme.hoverBackground : "transparent"
            }

            HoverHandler {
                id: rowHover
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
            Label {
                id: headerText

                objectName: "headerTitle"
                visible: row.isHeader
                x: 12
                anchors.verticalCenter: parent.verticalCenter
                width: Math.min(implicitWidth, Math.max(0, marks.x - 8 - x))
                textFormat: Text.PlainText
                elide: Text.ElideRight
                color: Roost.theme.text
                font: Roost.theme.groupFont
                text: row.isHeader ? (row.model.folded ? "▸ " : "▾ ") + (row.model.category === "" ? "Uncategorized" : root.oneLine(row.model.category)) : ""
            }

            Row {
                id: marks

                visible: row.isHeader
                anchors.right: parent.right
                anchors.rightMargin: 12
                anchors.verticalCenter: parent.verticalCenter
                spacing: 8

                Label {
                    objectName: "pinMark"
                    visible: row.isHeader && row.model.pinned
                    color: Roost.theme.textSecondary
                    font: Roost.theme.metaFont
                    text: "▲"
                }

                Label {
                    objectName: "headerUnread"
                    visible: row.isHeader && row.model.folded && row.model.unreadCount > 0
                    color: Roost.theme.accent
                    font: Roost.theme.metaFont
                    text: row.isHeader ? "● " + row.model.unreadCount : ""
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
                    width: parent.width
                    elide: Text.ElideRight
                    color: row.isOpen ? Roost.theme.accent : Roost.theme.text
                    font: row.isOpen ? Roost.theme.withWeight(Roost.theme.rowFont, Font.DemiBold) : Roost.theme.rowFont
                    text: row.isHeader ? "" : root.oneLine(row.model.title)
                }

                Label {
                    id: detailText

                    objectName: "sessionDetail"
                    textFormat: Text.PlainText
                    width: parent.width
                    visible: row.showsDetail
                    elide: Text.ElideMiddle
                    color: row.isWaiting ? Roost.theme.attention : Roost.theme.textSecondary
                    font: Roost.theme.smallFont
                    text: row.isHeader ? "" : root.oneLine(root.stateWord(row.model.state) + " · " + row.model.cwd)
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
                    list.forceActiveFocus();
                    root.openCurrent();
                }
            }
        }
    }

    // The form of a new session, in place of the head and the list. Tab and
    // Shift+Tab walk its controls; Esc, or the link back, cancels it. The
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

                PanelLink {
                    id: newBack

                    objectName: "sessionsNewBack"
                    x: 16
                    y: 18
                    text: "← Sessions"
                    KeyNavigation.tab: newTaskField
                    KeyNavigation.backtab: newCreate
                    onClicked: root.closeNewForm()
                }

                Label {
                    id: newTitle

                    objectName: "sessionsNewTitle"
                    x: 20
                    anchors.top: newBack.bottom
                    anchors.topMargin: 16
                    color: root.textColor
                    font: Roost.theme.titleFont
                    text: "New session"
                }

                Column {
                    id: newFields

                    x: 20
                    anchors.top: newTitle.bottom
                    anchors.topMargin: 20
                    width: parent.width - 40
                    spacing: 8

                    Label {
                        color: Roost.theme.textSecondary
                        font: Roost.theme.withWeight(Roost.theme.metaFont, Font.DemiBold)
                        text: "Task"
                    }

                    PanelField {
                        id: newTaskField

                        objectName: "sessionsNewTask"
                        width: parent.width
                        text: root.draftTask
                        onTextEdited: root.draftTask = text
                        onAccepted: root.createFromForm()
                        KeyNavigation.tab: newNameField
                        KeyNavigation.backtab: newBack
                    }

                    Label {
                        topPadding: 8
                        color: Roost.theme.textSecondary
                        font: Roost.theme.withWeight(Roost.theme.metaFont, Font.DemiBold)
                        text: "Name"
                    }

                    PanelField {
                        id: newNameField

                        objectName: "sessionsNewName"
                        width: parent.width
                        placeholderText: "Named by the agent"
                        text: root.draftName
                        onTextEdited: root.draftName = text
                        onAccepted: root.createFromForm()
                        KeyNavigation.tab: newAgentBox
                        KeyNavigation.backtab: newTaskField
                    }

                    Label {
                        topPadding: 8
                        color: Roost.theme.textSecondary
                        font: Roost.theme.withWeight(Roost.theme.metaFont, Font.DemiBold)
                        text: "Agent"
                    }

                    PanelComboBox {
                        id: newAgentBox

                        objectName: "sessionsNewAgent"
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
                        KeyNavigation.tab: newDirectoryField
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
                        topPadding: 8
                        color: Roost.theme.textSecondary
                        font: Roost.theme.withWeight(Roost.theme.metaFont, Font.DemiBold)
                        text: "Directory"
                    }

                    PanelField {
                        id: newDirectoryField

                        objectName: "sessionsNewDirectory"
                        width: parent.width
                        text: root.draftDirectory
                        onTextEdited: {
                            root.draftDirectory = text;
                            root.newProblem = "";
                        }
                        onAccepted: root.createFromForm()
                        KeyNavigation.tab: newCategoryBox
                        KeyNavigation.backtab: newAgentBox
                    }

                    Label {
                        topPadding: 8
                        color: Roost.theme.textSecondary
                        font: Roost.theme.withWeight(Roost.theme.metaFont, Font.DemiBold)
                        text: "Category"
                    }

                    PanelComboBox {
                        id: newCategoryBox

                        objectName: "sessionsNewCategory"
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

                    PanelField {
                        id: newCategoryName

                        objectName: "sessionsNewCategoryName"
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

                    PanelButton {
                        id: newCreate

                        objectName: "sessionsNewCreate"
                        primary: true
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
                    }
                }
            }
        }

        Connections {
            target: root.Window.window

            function onActiveFocusItemChanged() {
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
            padding: 18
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
            bottomPadding: 4
            visible: text !== ""
            color: sessionsList.readOnly ? Roost.theme.error : Roost.theme.warning
            font: Roost.theme.metaFont
            wrapMode: Text.Wrap
            text: root.storeProblemText(sessionsList.problem, sessionsList.readOnly)
        }

        // The prompt, one for the whole footer: the category and the name of a
        // session, and the Task, the Directory and the Category of a new one.
        // Enter submits, Esc cancels; the text is typed as it is, not through
        // bindingKey, so that any layout types its letters.
        Column {
            objectName: "sessionsPrompt"
            width: parent.width
            visible: root.promptKind !== ""
            bottomPadding: 4

            Item {
                width: parent.width
                height: promptInput.implicitHeight + 4

                Label {
                    id: promptLabel

                    objectName: "sessionsPromptLabel"
                    anchors.left: parent.left
                    anchors.leftMargin: Roost.theme.panelPadding
                    anchors.verticalCenter: parent.verticalCenter
                    color: Roost.theme.textSecondary
                    font: Roost.theme.rowFont
                    text: root.promptLabels[root.promptKind] ?? ""
                }

                TextInput {
                    id: promptInput

                    objectName: "sessionsPromptInput"
                    anchors.left: promptLabel.right
                    anchors.leftMargin: 6
                    anchors.right: parent.right
                    anchors.rightMargin: Roost.theme.panelPadding
                    anchors.verticalCenter: parent.verticalCenter
                    clip: true
                    // A TextInput does not inherit the font of the window; the
                    // label beside it does.
                    font: promptLabel.font
                    color: root.textColor
                    selectionColor: Roost.theme.selection
                    selectByMouse: true
                    // The task is on its way: what is typed now would not go
                    // with it.
                    readOnly: root.promptStarting

                    onAccepted: root.submitPrompt()
                    // The reason of a directory is about what was typed.
                    onTextEdited: {
                        if (root.promptKind === "newDirectory") {
                            root.promptProblem = "";
                        }
                    }
                    // A tap on the list takes the keyboard away: the prompt is
                    // dropped. Not when the whole window lost the focus, nor
                    // when the dialog of a refused start took it.
                    onActiveFocusChanged: {
                        if (!activeFocus && root.promptKind !== "" && Window.active && root.trustAsk === null) {
                            root.cancelPrompt();
                        }
                    }

                    Keys.onEscapePressed: root.cancelPrompt()
                    // Tab does not leave the field: it would take the
                    // keyboard to the list and drop what was typed.
                    Keys.onTabPressed: event => event.accepted = true
                    Keys.onBacktabPressed: event => event.accepted = true
                    // A digit 1-9 in an empty category field (of `c` or of
                    // `n`) picks the category with that number.
                    Keys.onPressed: event => {
                        const index = event.key - Qt.Key_1;
                        const plain = (event.modifiers & ~Qt.KeypadModifier) === Qt.NoModifier;
                        if (!root.promptStarting && root.promptPicksCategory && text === "" && plain && index >= 0 && index < 9 && index < sessionsList.knownCategories.length) {
                            text = sessionsList.knownCategories[index];
                            root.submitPrompt();
                            event.accepted = true;
                        }
                    }
                }
            }

            // The start of n: under way, or why it failed (the task is as
            // typed), or why the directory is none.
            Label {
                objectName: "sessionsPromptProblem"
                textFormat: Text.PlainText
                width: parent.width
                leftPadding: Roost.theme.panelPadding
                rightPadding: Roost.theme.panelPadding
                visible: root.promptStarting || root.promptProblem !== ""
                color: root.promptStarting ? Roost.theme.textMuted : Roost.theme.error
                font: Roost.theme.metaFont
                wrapMode: Text.Wrap
                text: root.promptStarting ? "Starting…" : root.promptProblem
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
            bottomPadding: 4
            visible: root.notice !== ""
            color: Roost.theme.textSecondary
            font: Roost.theme.metaFont
            wrapMode: Text.Wrap
            text: root.notice
        }

        // The failure of a command: stays until the next command or Esc.
        Label {
            objectName: "sessionsError"
            textFormat: Text.PlainText
            width: parent.width
            leftPadding: Roost.theme.panelPadding
            rightPadding: Roost.theme.panelPadding
            bottomPadding: 4
            visible: root.noticeError !== ""
            color: Roost.theme.error
            font: Roost.theme.metaFont
            wrapMode: Text.Wrap
            text: root.noticeError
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

    // The keys that work, over the list: `?` or Esc closes it.
    Rectangle {
        objectName: "sessionsHelp"
        anchors.fill: parent
        visible: root.helpOpen
        // The corners of the card the panel sits in.
        radius: Roost.theme.radiusCard
        color: Roost.theme.overlayBackground

        TapHandler {
            onTapped: root.helpOpen = false
        }

        Column {
            anchors.fill: parent
            anchors.margins: 12
            spacing: 10

            Label {
                color: root.textColor
                font.bold: true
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
