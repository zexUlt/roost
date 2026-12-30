import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQml.Models
import Roost.Api
import RoostChat
import "AdapterDownload.js" as Download

// The panel chat.view (design.md §5, 07-agent-adapters.md "Chat", ADR 015): the
// chat of the session in its input `session`, a SessionRef {agent, id}. The
// data is the commands and events of the agent's backend under
// `<agent>.chat.`; the ChatModel of module RoostChat holds the rules of `rev`
// and `seq`, and this file only hands it what the bus and the commands bring:
// it subscribes, calls awaitSnapshot(), runs `open` and applies the answer.
//
// The panel opens the session while it is in the layout and the window is
// connected, and closes it when it is closed (the loader sets `unloading`) or
// `session` changes; hiding it keeps the chat. After a reconnect and
// after `session.adapterStarted` of the agent's plugin it runs `close`, then
// `open`, so that the count of opens of the backend does not grow. Each opened
// session gets a new model: the items of the previous one are never shown.
//
// What is on screen:
//  - the runtime of the agent's reader (`consent`, `declined`, `installing`,
//    `failed`) stands in for the feed and the input, as one line with "Open
//    Settings" (the question, the download and Cancel are on the settings page
//    of the plugin) and "Answer in terminal";
//  - otherwise the feed: markdown of the assistant, the cards of tools with
//    their output and diffs, the plan card, notices; the line of the state (working, waiting
//    for the person); the input with Send and Interrupt;
//  - "Answer in terminal" (on a tool that waits and on the state line `blocked`)
//    runs the command sessions.open of the list, which opens nothing while the
//    list shows a question, the help or a refill. There are no approve or deny
//    buttons: the keys that answer a prompt are not verified (ADR 015).
//
// The unsent draft of each session (the text, the pasted pictures, the answer
// on a card) is in the singleton ChatDrafts, which outlives the panel.
//
// Keyboard: the panel is a focus scope that holds the input (or the first
// button of the line), so that the focus commands of the layout land there.
// Enter sends, Shift+Enter is a new line, PageUp and PageDown in the input
// scroll the feed; Tab goes on to the feed, which scrolls by Up, Down, PageUp,
// PageDown, Home and End and has the focus ring, and to the buttons.
FocusScope {
    id: root

    objectName: "chatPanel"
    focus: true

    // Set by the loader before Component.onCompleted: the id of the plugin of
    // the panel, whose settings page "Open Settings" opens.
    property string pluginId

    // A SessionRef, {agent, id}, or null; the input of the panel.
    property var session: null

    // The call that started the subagent whose chat is shown in place of the
    // session's own, "" for the session's; and what the call says of it. The
    // chat of a subagent is only read: it has no input.
    property string subagent: ""
    property string subagentTitle: ""

    function openSubagent(call, title) {
        subagentTitle = title;
        subagent = call;
        // After the list that asked has given the keyboard back.
        Qt.callLater(takeKeyboard);
    }

    function closeSubagent() {
        subagent = "";
        Qt.callLater(takeKeyboard);
    }

    onSubagentChanged: sync()
    // Esc in the chat of a subagent goes back; the popups take their own first.
    Keys.onEscapePressed: event => {
        event.accepted = subagent !== "";
        if (event.accepted) {
            closeSubagent();
        }
    }

    // An answer of the person on the card is on its way; why it was refused.
    property bool answeringDialog: false
    property string dialogError: ""

    function answerDialog(dialogId, answer) {
        if (chat === null || openedRef === null || answeringDialog || Roost.commands === null) {
            return;
        }
        answeringDialog = true;
        dialogError = "";
        const model = chat;
        const ref = openedRef;
        const key = shownDraftKey;
        Roost.commands.run(ref.agent + ".chat.answer", {
            "session": ref.id,
            "dialog": dialogId,
            "answer": answer
        }, error => {
            if (!error) {
                ChatDrafts.setCard(key, null);
            }
            if (chat !== model) {
                return;
            }
            answeringDialog = false;
            if (error) {
                dialogError = "Not answered: " + errorText(error);
            }
        // The card goes with the next status of the session.
        });
    }

    // The person asks for the terminal of the session ("Answer in terminal").
    // A slot of the window that holds this panel in place of a terminal shows
    // the terminal of the session on it (roost/PanelSlot.qml); a layout that
    // has a terminal beside the panel does not listen, and the command of the
    // list opens the session there.
    signal terminalRequested

    // The least size of the panel (the window reads them, PanelSlot.qml), from
    // the font: a line of the input and the feed asks for the room of its
    // letters, so a large interface font makes the panel wider and taller.
    readonly property real minimumWidth: 2 * Roost.theme.panelPadding + Math.ceil(32 * panelMetrics.averageCharacterWidth)
    readonly property real minimumHeight: 2 * Roost.theme.panelPadding + Math.ceil(12 * panelMetrics.lineSpacing)

    // Set by the loader before it destroys the panel (the owner is still
    // alive then): the session is closed while its commands have an owner.
    property bool unloading: false

    // The panel reads the session while it is in the layout, with a session,
    // connected. Hiding it (another tab) keeps the chat and its place.
    readonly property bool wanted: !unloading && session !== null && session !== undefined && String(session.agent) !== "" && String(session.id) !== "" && Roost.connected && Roost.commands !== null && Roost.bus !== null

    // The ChatModel of the opened session, or null.
    property var chat: null
    // {agent, id} that is open at the backend, or null.
    property var openedRef: null
    // An open whose close could not be sent (the window was not connected).
    property var staleRef: null
    // Why `open` failed, if it did.
    property string openError: ""
    // The agent has no chat: its plugin has no command `<agent>.chat.open`.
    property bool noChat: false
    // Why the last `send` or `interrupt` failed.
    property string actionError: ""
    onActionErrorChanged: {
        if (actionError !== "") {
            Accessible.announce(actionError, Accessible.Assertive);
        }
    }
    // A send of the shown session is not answered yet (ChatDrafts.send).
    readonly property bool sending: ChatDrafts.sending[shownDraftKey] === true
    // A picture of a message opens in the system viewer (as the Files panel opens a file). Off in a test.
    property bool openExternally: true
    signal imageOpened(url file)
    function openImage(file) {
        imageOpened(file);
        if (openExternally) {
            Qt.openUrlExternally(file);
        }
    }
    // The pictures pasted into the input and not sent yet: {mime, data
    // (base64), bytes}; those of the draft of the shown session. The window
    // keeps them in memory; the backend writes the files.
    property var images: []
    // What one message carries (the backend refuses more): the frame of the
    // protocol is 16 MiB, and base64 is a third larger.
    readonly property int maxImages: 8
    readonly property int maxImageBytes: 5 * 1024 * 1024
    readonly property int maxImagesBytes: 10 * 1024 * 1024
    // Ids of the subscriptions of the opened session.
    property var subscriptions: []
    // Counts opens: an answer of an earlier one is dropped.
    property int epoch: 0
    // The feed is at its end and stays there when items come.
    property bool following: true

    // `settings.expandThoughts` of the plugin's document: every thought of the
    // feed shows its whole text.
    property bool expandThoughts: false
    // `settings.claudeStatusLine`: the status line of Claude Code under the
    // bar. Off, the backend does not run the command.
    property bool claudeStatusLine: false
    onClaudeStatusLineChanged: if (!claudeStatusLine) {
        sendColumns(0);
    }

    // Asked before `open`: roostd answers store.get itself and in order, so the
    // rows are made already unfolded.
    function readSettings() {
        Roost.store.get(pluginId, (error, result) => {
            if (!error) {
                applyDocument(result.document);
            }
        });
    }

    // Folds or unfolds every thought. What the person reads keeps its place,
    // and a feed at its end stays there.
    function applyDocument(document) {
        claudeStatusLine = document?.settings?.claudeStatusLine === true;
        const expand = document?.settings?.expandThoughts === true;
        if (expand === expandThoughts) {
            return;
        }
        const atEnd = following || feed.isAtEnd();
        let row = feed.indexAt(0, feed.contentY + 1);
        if (row < 0) {
            row = feed.indexAt(0, feed.contentY + 1 + feed.spacing);
        }
        const item = row >= 0 ? feed.itemAtIndex(row) : null;
        const offset = item ? feed.contentY - item.y : 0;
        expandThoughts = expand;
        feed.forceLayout();
        if (atEnd) {
            following = true;
            feed.positionViewAtEnd();
        } else if (item) {
            feed.positionViewAtIndex(row, ListView.Beginning);
            feed.contentY += Math.min(offset, feed.itemAtIndex(row)?.height ?? 0);
            // A feed that now ends in the view follows again.
            following = feed.isAtEnd();
        }
        // A page of history on its way comes back to the place as it is now.
        if (feed.anchorRow >= 0) {
            feed.captureAnchor();
        }
    }

    Connections {
        target: Roost.store

        function onChanged(plugin, document) {
            if (plugin === root.pluginId) {
                root.applyDocument(document);
            }
        }
    }

    readonly property string state: chat ? chat.state : ""
    readonly property string runtimeState: chat ? chat.runtimeState : ""
    // The line instead of the feed: one of consent, declined, installing,
    // failed (the runtime, or an open that failed), else "".
    readonly property string lineKind: {
        if (openError !== "" || noChat) {
            return "failed";
        }
        const runtime = runtimeState;
        return runtime === "consent" || runtime === "declined" || runtime === "installing" || runtime === "failed" ? runtime : "";
    }
    readonly property bool feedShown: chat !== null && lineKind === ""
    // A dialog of the terminal is open (`detail` of the state is what the
    // session waits for): Enter of a message would pick its option. A
    // `blocked` without `detail` (a question in plain text) takes a message.
    readonly property bool dialogOpen: state === "blocked" && chat !== null && !!chat.detail
    readonly property string dialogText: {
        if (chat !== null && chat.dialog.id !== undefined) {
            return "Answer above";
        }
        // The state line says where to answer; the field says why it is off.
        return "Sending is off while a dialog is open";
    }
    // The chat takes messages: the feed is there, and it is the session's own.
    readonly property bool inputShown: feedShown && subagent === ""
    readonly property bool canSend: inputShown && !dialogOpen && !sending && (input.text.trim() !== "" || images.length > 0)
    readonly property bool canInterrupt: inputShown && state === "working"
    // The panel shows the session: the window counts it as seen, and says no
    // desktop notification of it (window.shownSessions, 19-ux.md). The chat of
    // a subagent does not show what the session asks.
    readonly property bool showsSession: visible && inputShown && session !== null && session !== undefined

    // The input, or the feed of a chat that has none.
    function focusInput() {
        (inputShown ? input : feed).forceActiveFocus(inputShown ? Qt.OtherFocusReason : Qt.TabFocusReason);
    }

    // The keyboard goes to the input, or to the first button of the line
    // ("Answer in terminal" when the agent has no chat and there is no other).
    function takeKeyboard() {
        forceActiveFocus();
        if (feedShown) {
            focusInput();
        } else {
            (noChat ? lineAnswer : linePrimary).forceActiveFocus(Qt.TabFocusReason);
        }
    }

    // A popup of the panel (the list of the pull requests, a menu) has the
    // keyboard: it is in the overlay, outside of the panel's items.
    function popupHasKeyboard() {
        let item = Window.activeFocusItem;
        if (!item) {
            return false;
        }
        for (; item; item = item.parent) {
            if (item === root) {
                return false;
            }
        }
        return true;
    }

    function errorText(error) {
        return error && error.message ? String(error.message) : "failed";
    }

    function sameRef(a, b) {
        return a !== null && b !== null && a.agent === b.agent && a.id === b.id;
    }

    // Opens or closes the session so that it matches what is wanted now.
    // The pair is taken from `session` whole, never from two bindings that
    // change one after the other.
    function sync() {
        // `wanted` may be stale while `session` is changing (this runs from its
        // change handler), so the session is checked here too.
        const want = wanted && session ? {
            "agent": String(session.agent),
            // The backend's id of the chat of a subagent (07-agent-adapters.md).
            "id": String(session.id) + (subagent !== "" ? "--" + subagent : "")
        } : null;
        if (openedRef !== null && !sameRef(openedRef, want)) {
            closeSession();
        }
        if (staleRef !== null && Roost.connected && Roost.commands !== null) {
            // The backend may still count the opens of this window from
            // before the reconnect, shown or not.
            runClose(staleRef);
            staleRef = null;
        }
        if (want !== null && openedRef === null) {
            openSession(want);
        }
    }

    onWantedChanged: sync()
    // The session whose draft is in the input, and whether the input is being
    // set from the draft, which is no edit.
    property string shownDraftKey: ""
    property bool loadingDraft: false
    // The draft changed under the panel; the card of the feed takes its part.
    signal draftLoaded

    function draftKey(ref) {
        return ref ? String(ref.agent) + "\n" + String(ref.id) : "";
    }

    // The input gets the draft of the session that is shown now; the draft of
    // the session before has every edit already.
    function switchDraft() {
        const key = draftKey(session);
        if (key === shownDraftKey) {
            return;
        }
        shownDraftKey = key;
        loadDraft();
        ChatDrafts.flush();
    }

    function loadDraft() {
        const text = ChatDrafts.text(shownDraftKey);
        images = ChatDrafts.images(shownDraftKey);
        if (input.text !== text) {
            loadingDraft = true;
            input.text = text;
            input.cursorPosition = input.length;
            loadingDraft = false;
        }
    }

    Connections {
        target: ChatDrafts

        // Another panel of the session, the answer of the store, a send.
        function onChanged(key, source) {
            if (key === root.shownDraftKey && source !== root) {
                root.loadDraft();
                root.draftLoaded();
            }
        }

        function onSendFinished(key, error) {
            if (key === root.shownDraftKey && error) {
                // `unconfirmed`: the message may have gone, and the text says so.
                root.actionError = (error.data && error.data.unconfirmed === true ? "" : "Not sent: ") + root.errorText(error);
            }
        }
    }

    onUnloadingChanged: if (unloading) {
        ChatDrafts.flush();
    }

    onSessionChanged: {
        const another = draftKey(session) !== shownDraftKey;
        switchDraft();
        if (another) {
            subagent = "";
        }
        refreshInfo();
        sync();
    }

    // `close` whose failure nobody needs: the session is gone either way.
    function runClose(ref) {
        Roost.commands.run(ref.agent + ".chat.close", {
            "session": ref.id
        }, () => {});
    }

    // Closes and opens again: Retry, an adapter that started anew.
    function restart() {
        closeSession();
        sync();
    }

    function subscribe(pattern, handler) {
        subscriptions.push(Roost.bus.subscribe(pattern, root, handler));
    }

    function openSession(ref) {
        const mine = ++epoch;
        const model = chatComponent.createObject(root);
        chat = model;
        openedRef = ref;
        openError = "";
        noChat = false;
        actionError = "";
        categoriesRefusal = "";
        following = true;
        readSettings();
        model.historyRequested.connect(before => requestHistory(model, ref, before));
        model.modelRequested.connect(value => requestSwitch(model, ref, "setModel", {
                "model": value
            }));
        model.effortRequested.connect(value => requestSwitch(model, ref, "setEffort", {
                "effort": value
            }));
        model.contextRequested.connect(() => requestContext(model, ref));
        lastSwitch = {};
        const prefix = ref.agent + ".chat.";
        try {
            // Subscribed before `open`: what comes before the snapshot is kept.
            subscribe(prefix + ref.id + ".*", (name, payload) => {
                if (chat === model) {
                    model.applyEvent(name.slice(prefix.length + ref.id.length + 1), payload);
                }
            });
            subscribe(prefix + "runtime", (name, payload) => {
                if (chat === model) {
                    model.applyRuntime(payload);
                }
            });
            subscribe("session.adapterStarted", (name, payload) => {
                if (chat === model && (payload?.agents ?? []).indexOf(ref.agent) >= 0) {
                    restart();
                }
            });
        } catch (error) {
            openError = String(error);
            return;
        }
        model.awaitSnapshot();
        Roost.commands.run(prefix + "open", {
            "session": ref.id
        }, (error, result) => {
            if (mine !== epoch) {
                return;
            }
            if (error) {
                // Not a failure of the chat: the agent has none.
                noChat = /^no plugin has command .*\.chat\.open$/.test(errorText(error));
                openError = errorText(error);
                Accessible.announce(noChat ? "This agent has no chat." : "Chat could not start: " + openError, Accessible.Assertive);
            } else {
                model.applySnapshot(result);
                if (claudeStatusLine) {
                    statusLine.tellColumns();
                }
                // An ask made before the chat was open was refused: ask again.
                if (input.text.startsWith("/")) {
                    slashBegun = true;
                    askCommands();
                }
            }
        });
    }

    function closeSession() {
        const ref = openedRef;
        const model = chat;
        epoch++;
        for (const id of subscriptions) {
            Roost.bus.unsubscribe(id);
        }
        subscriptions = [];
        openedRef = null;
        chat = null;
        openError = "";
        noChat = false;
        actionError = "";
        // The commands are the session's own.
        slashCommands = [];
        slashBegun = false;
        slashAsked++;
        if (model !== null) {
            model.destroy();
        }
        if (ref === null) {
            return;
        }
        if (Roost.connected && Roost.commands !== null) {
            runClose(ref);
        } else {
            staleRef = ref;
        }
    }

    function requestSwitch(model, ref, verb, args) {
        actionError = "";
        const session = ref.agent + "/" + ref.id;
        askedSwitch = verb === "setModel" ? {
            "session": session,
            "kind": "model",
            "to": args.model
        } : {
            "session": session,
            "kind": "effort",
            "to": args.effort
        };
        args.session = ref.id;
        Roost.commands.run(ref.agent + ".chat." + verb, args, error => {
            if (chat === model && error) {
                // `unconfirmed`: the command may have gone, as a message of send.
                const prefix = verb === "setModel" ? "Model not changed: " : "Effort not changed: ";
                actionError = (error.data && error.data.unconfirmed === true ? "" : prefix) + errorText(error);
            }
        });
    }

    // Said in the context card, which stays open over the input.
    property string categoriesRefusal: ""
    onCategoriesRefusalChanged: if (categoriesRefusal !== "")
        Accessible.announce(categoriesRefusal, Accessible.Assertive)

    // An answer or its failure is newer than the refusal before it.
    readonly property string categoriesAnswer: chat === null ? "" : (chat.categories.state === "failed") + " " + chat.categories.count
    onCategoriesAnswerChanged: categoriesRefusal = ""

    function requestContext(model, ref) {
        actionError = "";
        categoriesRefusal = "";
        const before = categoriesAnswer;
        Roost.commands.run(ref.agent + ".chat.readContext", {
            "session": ref.id
        }, error => {
            if (chat === model && error) {
                const unconfirmed = error.data && error.data.unconfirmed === true;
                if (unconfirmed && categoriesAnswer !== before) {
                    return;
                }
                const text = (unconfirmed ? "" : "Categories not read: ") + errorText(error);
                if (bar.contextShown) {
                    categoriesRefusal = text;
                } else {
                    actionError = text;
                }
            }
        });
    }

    // The `switching` of the status before, with the value it started from.
    property var lastSwitch: ({})
    // The last switch chosen in this panel ({session, kind, to}), until its
    // end is said: it outlives a visit to another session.
    property var askedSwitch: ({})

    // A switch that failed is said where the errors of the chat's actions are,
    // if this panel saw it go or asked for it (the backend keeps the refusal,
    // so a chat opened later has it too); one that ended with another value is
    // said to the screen reader.
    function followSwitch() {
        const now = chat.switching;
        const before = lastSwitch;
        const valueOf = kind => kind === "model" ? chat.modelName : chat.effort;
        if (now.kind === undefined) {
            lastSwitch = {};
            if (before.was !== undefined) {
                askedSwitch = {};
            }
            if (before.was !== undefined && before.state !== "failed" && valueOf(before.kind) !== before.was) {
                Accessible.announce(before.kind === "model" ? "Model changed to " + chat.modelName : "Effort changed to " + bar.effortLabel(chat.effort));
            }
            return;
        }
        const same = before.kind === now.kind && before.to === now.to;
        lastSwitch = {
            "kind": now.kind,
            "to": now.to,
            "state": now.state,
            "was": same ? before.was : valueOf(now.kind)
        };
        const asked = askedSwitch.session === openedRef.agent + "/" + openedRef.id && askedSwitch.kind === now.kind && askedSwitch.to === now.to;
        if (now.state === "failed" && (same ? before.state !== "failed" : asked)) {
            askedSwitch = {};
            actionError = (now.kind === "model" ? "Model not changed: " : "Effort not changed: ") + (now.text || "Claude Code refused it");
        }
    }

    Connections {
        target: root.chat

        function onStatusChanged() {
            root.followSwitch();
        }
    }

    // A command whose argument is typed by the person: it goes before the
    // draft, which stays.
    function typeCommand(command) {
        input.forceActiveFocus();
        if (!input.text.startsWith(command)) {
            input.insert(0, command + " ");
        }
        input.cursorPosition = input.length;
    }

    // The page of history before `before`; the answer or the failure goes to
    // the model that asked.
    function requestHistory(model, ref, before) {
        feed.captureAnchor();
        Roost.commands.run(ref.agent + ".chat.history", {
            "session": ref.id,
            "before": before,
            "limit": 200
        }, (error, result) => {
            if (chat !== model) {
                return;
            }
            if (error) {
                model.historyFailed(before);
            } else {
                model.applyHistory(before, result);
            }
        });
    }

    // The commands that open a card of the bar instead of going to the agent,
    // when typed with no argument.
    readonly property var cardCommands: ({
            "model": {
                "card": "model",
                "description": "Change the model"
            },
            "effort": {
                "card": "effort",
                "description": "Change the effort"
            },
            "context": {
                "card": "context",
                "description": "Show the context"
            },
            "usage": {
                "card": "usage",
                "description": "Show the plan usage"
            },
            "cost": {
                "card": "usage",
                "description": "Show the plan usage"
            }
        })
    // Those whose card is there now, by name. A string: a new status of the
    // same cards does not reset the list of suggestions.
    readonly property string cardNames: Object.keys(cardCommands).filter(name => bar.canOpen(cardCommands[name].card)).join(" ")

    // For the commands of the window (roost/LayoutView.qml): opens a card of
    // the bar, or says why it cannot.
    function openCard(card) {
        if (bar.openCard(card)) {
            return "";
        }
        return ({
                "model": "this chat has no model to change",
                "effort": "this chat has no effort to change",
                "context": "this chat has no context to show yet",
                "usage": "this chat has no plan limits to show yet"
            })[card];
    }

    function send() {
        const text = input.text;
        if (!canSend) {
            return;
        }
        actionError = "";
        // With pictures it is a message, and a card that is not there leaves
        // the command to the agent.
        const typed = text.trim();
        const name = typed.slice(1);
        if (images.length === 0 && typed.startsWith("/") && cardCommands.hasOwnProperty(name) && bar.canOpen(cardCommands[name].card)) {
            // First: the Send button, off with the field empty, would take
            // the keyboard back from the card.
            input.forceActiveFocus();
            input.clear();
            bar.openCard(cardCommands[name].card);
            return;
        }
        const ref = openedRef;
        const sentImages = images;
        const args = {
            "session": ref.id
        };
        // Pictures alone are a message: the backend sends only Enter after them.
        if (text.trim() !== "") {
            args.text = text;
        }
        if (sentImages.length > 0) {
            args.images = sentImages.map(image => ({
                        "mime": image.mime,
                        "data": image.data
                    }));
        }
        ChatDrafts.send(ref, shownDraftKey, args, text, sentImages);
    }

    function mebibytes(bytes) {
        return (bytes / (1024 * 1024)).toFixed(1) + " MiB";
    }

    // Cmd+V or Ctrl+V with a picture on the clipboard: a thumbnail over the
    // input. A picture over a limit is not added, and the line above the input
    // says which limit.
    function pasteImage() {
        const image = ChatClipboard.takeImage();
        if (!image.data) {
            actionError = "Could not read the image from the clipboard.";
            return;
        }
        const total = images.reduce((sum, one) => sum + one.bytes, 0);
        if (image.bytes > maxImageBytes) {
            actionError = "Image not added: it is " + mebibytes(image.bytes) + ", and one image can be up to " + mebibytes(maxImageBytes) + ". Copy a smaller one.";
        } else if (images.length >= maxImages || total + image.bytes > maxImagesBytes) {
            actionError = "Image not added: a message takes up to " + maxImages + " images and " + mebibytes(maxImagesBytes) + " together. Remove one or send first.";
        } else {
            actionError = "";
            ChatDrafts.setImages(shownDraftKey, images.concat([image]));
        }
    }

    function removeImage(index) {
        ChatDrafts.setImages(shownDraftKey, images.filter((image, at) => at !== index));
        input.forceActiveFocus();
    }

    // The width of the column in characters: the status line command reads it
    // as COLUMNS. A session that is not open answers with an error, which is
    // of no use to the person.
    function sendColumns(columns) {
        const ref = openedRef;
        if (ref && subagent === "") {
            Roost.commands.run(ref.agent + ".chat.columns", {
                "session": ref.id,
                "columns": columns
            }, error => {});
        }
    }

    // The slash commands and skills of the session, [{name, description,
    // hint?}], as the backend answered at the last `/` that began the input.
    property var slashCommands: []
    // Whether the input began with `/` at its last edit: the next `/` that
    // begins it asks the backend again (its first answer may lack the
    // adapter's built-ins, and nothing tells when they arrive).
    property bool slashBegun: false
    // The number of the last ask; an answer to an older one is dropped.
    property int slashAsked: 0
    // Esc closed the list; it stays closed until the next edit of the input.
    property bool slashClosed: false
    // The text after `/` up to the first space; null when the input is not a
    // command name being typed (no `/` first, or a space already after it).
    readonly property var slashQuery: {
        const text = input.text;
        return text.startsWith("/") && !/\s/.test(text) ? text.slice(1).toLowerCase() : null;
    }
    // The commands for the name typed so far: those it begins first, then
    // those that hold its letters in order; the backend's order within each.
    readonly property var slashMatches: {
        const query = slashQuery;
        if (query === null) {
            return [];
        }
        const begins = [];
        const holds = [];
        // The commands of the cards are offered also when the agent did not
        // name them.
        const added = cardNames.split(" ").filter(name => name !== "" && !slashCommands.some(command => command.name === name)).map(name => ({
                    "name": name,
                    "description": cardCommands[name].description
                }));
        for (const command of slashCommands.concat(added)) {
            const name = command.name.toLowerCase();
            if (name.startsWith(query)) {
                begins.push(command);
                continue;
            }
            let at = 0;
            for (const letter of query) {
                at = name.indexOf(letter, at) + 1;
                if (at === 0) {
                    break;
                }
            }
            if (at > 0) {
                holds.push(command);
            }
        }
        return begins.concat(holds);
    }
    readonly property bool slashShown: feedShown && input.activeFocus && !slashClosed && slashMatches.length > 0

    function askCommands() {
        const ref = openedRef;
        if (!ref || subagent !== "") {
            return;
        }
        const mine = ++slashAsked;
        Roost.commands.run(ref.agent + ".chat.commands", {
            "session": ref.id
        }, (error, result) => {
            if (mine !== slashAsked) {
                return;
            }
            slashCommands = !error && result && Array.isArray(result.commands) ? result.commands.filter(command => typeof command.name === "string" && command.name !== "") : [];
        });
    }

    // The text of the input changed: a new `/` at its start asks the backend.
    function slashEdited() {
        slashClosed = false;
        slashPopup.currentIndex = -1;
        const begins = input.text.startsWith("/");
        if (begins && !slashBegun) {
            askCommands();
        }
        slashBegun = begins;
    }

    function interrupt() {
        if (!canInterrupt) {
            return;
        }
        // The button turns off when the session stops working: the keyboard
        // goes back to the input first.
        input.forceActiveFocus();
        actionError = "";
        const model = chat;
        const ref = openedRef;
        Roost.commands.run(ref.agent + ".chat.interrupt", {
            "session": ref.id
        }, error => {
            if (chat === model && error) {
                actionError = "Not interrupted: " + errorText(error);
            }
        });
    }

    // The command of the list that opens the session in its terminal.
    function answerInTerminal() {
        // The session first: the slot takes it from this panel when it shows
        // the terminal, and the panel has none then.
        const args = {
            "agent": session.agent,
            "id": session.id
        };
        // Before the command: the slot has to show the terminal when the list
        // opens it.
        terminalRequested();
        Roost.commands.runByPerson("sessions.open", args);
    }

    // Scrolls the feed to the tool call `id`, below the strip of the pinned
    // prompt when that is shown. A call that is older than the loaded history
    // is not found: nothing moves.
    function showCall(id) {
        const row = chat ? chat.rowOfItem(id) : -1;
        if (row < 0) {
            return;
        }
        feed.positionViewAtIndex(row, ListView.Beginning);
        if (chat.lastUserRow >= 0 && row > chat.lastUserRow && pinnedText.text !== "") {
            feed.contentY -= pinnedPrompt.height + 4;
        }
        following = feed.isAtEnd();
        feed.maybeLoadOlder();
    }

    // One line of plain text: the controls and the line breaks become spaces.
    function oneLine(text) {
        return String(text).replace(/[\u0000-\u001f\u007f-\u009f\s]/g, " ");
    }

    // The most characters of a text that a delegate lays out: a result of
    // megabytes would cost the GUI thread a layout of all of it for a card
    // that shows a few lines.
    readonly property int shownCharacters: 4000
    // The text of a person or of the agent is read whole, up to this.
    readonly property int shownTextCharacters: 65536
    function clip(text, limit = shownCharacters) {
        const whole = String(text);
        return whole.length > limit ? whole.slice(0, limit) + "…" : whole;
    }

    // The room around a block of code (ChatCodeBlocks draws its card over it)
    // and the height of the line of its language and Copy.
    // The padding grows with the font of the text (12 at the base size, always
    // on the 4-grid); the line is the target of Copy, 24 at the least.
    readonly property int codePadding: 12 * Math.max(1, Math.round(codeTextMetrics.height / 16))
    readonly property real codeLabelHeight: 4 * Math.ceil(Math.max(codeLabelMetrics.height, 24) / 4)

    FontMetrics {
        id: panelMetrics

        font: Roost.theme.rowFont
    }

    FontMetrics {
        id: codeTextMetrics

        font: Roost.theme.rowFont
    }

    FontMetrics {
        id: codeLabelMetrics

        font: Roost.theme.metaFont
    }

    // The colours of the code of a fence that names a language, from the
    // theme, so that they follow its light and dark.
    readonly property var codeColors: ({
            "comment": Roost.theme.textSecondary,
            "keyword": Roost.theme.accent,
            "string": Roost.theme.stateWorking,
            "number": Roost.theme.warning,
            "deleted": Roost.theme.error,
            "inserted": Roost.theme.stateWorking,
            "link": Roost.theme.accent
        })

    // The markdown of the assistant as the feed shows it: raw HTML is off in
    // the parser and the pictures are cut out, as a remote one would be
    // fetched by the window for text that an agent wrote. The code is coloured
    // in the background, so the colours come with a later run of the binding:
    // `revision` is its argument for that, and is not read here.
    function safeMarkdown(text, revision) {
        return ChatMarkdown.html(clip(text, shownTextCharacters), Roost.theme.rowFont, Roost.theme.terminalFont, codeColors, codePadding, codeLabelHeight);
    }

    // The selection of a message's TextEdit (chat.quote, the context menu
    // item and the button by the selection) as a quote in the input. Does
    // nothing without a selection, so a stale key or palette run is silent.
    function quoteSelection(textEdit) {
        if (textEdit === null || textEdit.selectedText === "" || !inputShown) {
            return;
        }
        const markdown = ChatMarkdown.quote(textEdit.textDocument, textEdit.selectionStart, textEdit.selectionEnd);
        if (markdown === "") {
            return;
        }
        insertQuote(markdown);
        // Quoted: the selection (kept while the keyboard is elsewhere) and
        // the button by it go.
        textEdit.deselect();
    }

    // The message that holds the selection (one at a time: a new selection
    // takes the old one away), or null. It stays while the keyboard is in
    // the palette, the button or the input, so they can quote it.
    property Item quoteSource: null

    // A message got or lost its selection.
    function noteSelection(textEdit) {
        if (textEdit.selectedText === "") {
            if (quoteSource === textEdit) {
                quoteSource = null;
            }
            return;
        }
        const old = quoteSource;
        quoteSource = textEdit;
        if (old !== null && old !== textEdit) {
            old.deselect();
        }
    }

    // `markdown` (already "> " lines) goes into the input at the cursor: on a
    // new line first if the cursor sits mid-line, then an empty line, and the
    // cursor after it (TextEdit.insert leaves the cursor at the end of what
    // it inserted). Quoting again repeats this at the new cursor.
    function insertQuote(markdown) {
        const cursor = input.cursorPosition;
        const lineStart = input.text.lastIndexOf("\n", cursor - 1) + 1;
        const midLine = cursor > lineStart;
        input.insert(cursor, (midLine ? "\n" : "") + markdown + "\n\n");
        input.forceActiveFocus();
    }

    // The rows of the diffs of a tool for a card: [{kind, text}], kind header,
    // add, del or context, at most `limit` of them (`diffRowLimit` if none is
    // given; a card passes Infinity: it shows what Allow allows, whole), and
    // how many were left out.
    readonly property int diffRowLimit: 60
    function diffRows(diffs, title, limit) {
        const most = limit ?? diffRowLimit;
        const rows = [];
        let left = 0;
        // The path is the title of the card when there is one diff of it.
        const single = (diffs ?? []).length === 1;
        for (const diff of diffs ?? []) {
            const fresh = [];
            if (diff.truncated || !single || oneLine(diff.path) !== oneLine(title)) {
                fresh.push({
                    "kind": "header",
                    "text": oneLine(diff.path) + (diff.truncated ? " (too large to show)" : "")
                });
            }
            for (const hunk of diff.hunks ?? []) {
                if (hunk.header) {
                    fresh.push({
                        "kind": "header",
                        "text": oneLine(hunk.header)
                    });
                }
                for (const line of hunk.lines ?? []) {
                    fresh.push({
                        "kind": line.kind,
                        "text": (line.kind === "add" ? "+" : line.kind === "del" ? "-" : " ") + oneLine(line.text)
                    });
                }
            }
            for (const row of fresh) {
                if (rows.length < most) {
                    rows.push(row);
                } else {
                    ++left;
                }
            }
        }
        if (left > 0) {
            rows.push({
                "kind": "header",
                "text": "… " + left + " more lines"
            });
        }
        return rows;
    }

    // How many lines a tool added and removed over all its diffs, for the pill
    // of an edit (not the rows of diffRows, which stop at diffRowLimit).
    function diffCounts(diffs) {
        let added = 0;
        let removed = 0;
        for (const diff of diffs ?? []) {
            for (const hunk of diff.hunks ?? []) {
                for (const line of hunk.lines ?? []) {
                    added += line.kind === "add" ? 1 : 0;
                    removed += line.kind === "del" ? 1 : 0;
                }
            }
        }
        return {
            "added": added,
            "removed": removed
        };
    }

    // The width of the column of text (message, request, plan, pill): its
    // readableColumns characters of the row font and the 8 of room at each side.
    readonly property real columnWidth: Math.round(Roost.theme.readableColumns * codeTextMetrics.averageCharacterWidth) + 16

    function diffColor(kind) {
        return kind === "add" ? Roost.theme.stateWorking : kind === "del" ? Roost.theme.error : Roost.theme.textSecondary;
    }

    // The text of the state line; empty when there is nothing to say.
    readonly property string stateText: {
        switch (state) {
        case "working":
            return "Working…";
        case "blocked":
            // A dialog of the terminal that the hook of the roost plugin did
            // not bring (a session that started before the plugin): no card
            // will come, the person answers in the terminal.
            if (dialogOpen && chat.dialog.id === undefined) {
                return "Waiting for an answer in the terminal";
            }
            return "Waiting for you" + (chat && chat.detail ? ": " + oneLine(chat.detail) : "");
        case "done":
            return "Done";
        case "failed":
            return "The session failed";
        case "removed":
            return "The session is gone";
        default:
            return "";
        }
    }

    Component {
        id: chatComponent

        ChatModel {}
    }

    Component.onDestruction: {
        if (openedRef !== null) {
            closeSession();
        }
    }

    Component.onCompleted: {
        if (Roost.commands !== null) {
            // The key, the menu and the palette run this when the panel has
            // the keyboard, on the message that holds the selection (the
            // palette has had the keyboard by then, and the message keeps it).
            // Without one the command does nothing and writes nothing
            // (16-keymap.md, principle 5): it is taken here (null), not
            // declined, or it would go on to roostd and land in the problems
            // strip.
            Roost.commands.registerCommand("chat.quote", () => {
                if (root.quoteSource === null) {
                    return null;
                }
                quoteSelection(root.quoteSource);
                return true;
            });
            // pulls.show opens the list of the panel that is shown: the
            // terminal declines while the slot shows this panel, and this
            // one declines while it is hidden.
            Roost.commands.registerCommand("pulls.show", () => {
                if (!root.visible) {
                    return Roost.commands.decline;
                }
                if (root.pullsButton !== null) {
                    root.pullsButton.show();
                }
                return null;
            });
        }
        refreshInfo();
        makePullsButton();
        sync();
    }

    // {title, cwd, state} of the shown session in Roost.sessions, or null when
    // it is not listed (yet) or the window has no API; the roles are the fields
    // of sessions.list in order: agent, id, title, cwd, state. The twin of
    // `info` in TerminalPanel.qml: plugins cannot share QML code.
    property var info: null

    // The shown session in rows `first`..`last` of Roost.sessions, or null.
    function findInfo(first, last) {
        let found = null;
        if (session && Roost.sessions !== null) {
            const count = Roost.sessions.rowCount();
            for (let row = Math.max(0, first); row <= Math.min(last, count - 1); ++row) {
                const at = Roost.sessions.index(row, 0);
                if (Roost.sessions.data(at, Qt.UserRole) === session.agent && Roost.sessions.data(at, Qt.UserRole + 1) === session.id) {
                    found = {
                        "title": Roost.sessions.data(at, Qt.UserRole + 2),
                        "cwd": Roost.sessions.data(at, Qt.UserRole + 3),
                        "state": Roost.sessions.data(at, Qt.UserRole + 4)
                    };
                    break;
                }
            }
        }
        return found;
    }

    // The whole model, for a change of the session or of the rows.
    function refreshInfo() {
        setInfo(findInfo(0, Number.MAX_SAFE_INTEGER));
    }

    // A change of rows `first`..`last`: only a row that is the session can
    // bring news of it.
    function refreshRows(first, last) {
        const found = findInfo(first, last);
        if (found !== null) {
            setInfo(found);
        }
    }

    // `info` changes only when the title, cwd or state does: the bindings of
    // the header wake on an assignment, equal or not.
    function setInfo(found) {
        const same = found === null || info === null ? found === info : found.title === info.title && found.cwd === info.cwd && found.state === info.state;
        if (!same) {
            info = found;
        }
    }

    // The words of the meta line; the twin of `stateWord` in TerminalPanel.qml.
    function stateWord(state) {
        return state === "blocked" || state === "needs_input" ? "waiting" : state;
    }

    Connections {
        target: Roost.sessions

        function onModelReset() {
            root.refreshInfo();
        }
        function onRowsInserted() {
            root.refreshInfo();
        }
        function onRowsRemoved() {
            root.refreshInfo();
        }
        function onDataChanged(topLeft, bottomRight) {
            root.refreshRows(topLeft.row, bottomRight.row);
        }
    }

    // The title the list shows for the session, its id if it has none.
    readonly property string panelTitle: !session ? "No session" : oneLine(info && info.title ? info.title : session.id)

    // `state · cwd`, as the header of the terminal; empty without a listed session.
    readonly property string panelSubtitle: !session || !info ? "" : oneLine([stateWord(info.state), info.cwd].filter(part => part).join(" · "))

    // The button of the pull requests, or null while the plugin `pulls` is
    // off; it is in `panelControls`, shown by the header of the layout
    // (PanelHeader.qml), which writes `panelControlsRoom`.
    property var pullsButton: null
    property real panelControlsRoom: Infinity
    property Item panelControls: Item {
        id: controls

        // The size of the button, none while it is not shown; the header
        // gives the item this size.
        implicitWidth: root.pullsButton !== null && root.pullsButton.visible ? root.pullsButton.width : 0
        implicitHeight: root.pullsButton !== null ? root.pullsButton.height : 0
    }

    function makePullsButton() {
        try {
            const button = Qt.createQmlObject("import RoostPulls\nPullsButton {}", controls, "PullsButton");
            button.session = Qt.binding(() => root.session);
            button.maxWidth = Qt.binding(() => root.width - 32);
            // Room for the icon and the full words, else the compact form.
            button.room = Qt.binding(() => root.panelControlsRoom);
            pullsButton = button;
        } catch (error) {
            // The plugin `pulls` being off is a normal state, not a warning.
            console.info("chat: no pull requests button: " + error);
        }
    }

    Connections {
        target: Roost

        function onConnectedChanged() {
            // A window that comes back opens anew: the session was closed (or
            // left stale) when the connection went.
            if (Roost.connected && root.openedRef !== null) {
                root.restart();
            } else {
                // Hidden or without a session at the return: the close that
                // could not be sent still goes.
                root.sync();
            }
        }
    }

    // The runtime or the state changed under the keyboard: it stays in the
    // panel, on what is there now.
    onFeedShownChanged: {
        if (activeFocus || lineScope.activeFocus || inputScope.activeFocus) {
            // Not when it is already on the line (Tab came before this ran):
            // it would take the keyboard back to the first button.
            Qt.callLater(() => {
                // The panel may be gone by the time this runs.
                if (lineScope && !popupHasKeyboard() && (feedShown || !lineScope.activeFocus)) {
                    takeKeyboard();
                }
            });
        }
    }

    // The first line of the panel, under the header of the layout; `line`, the
    // hairline between the parts of one card.
    Rectangle {
        id: headSeparator

        objectName: "chatHeadSeparator"
        anchors.top: parent.top
        anchors.left: parent.left
        anchors.right: parent.right
        height: 1
        color: Roost.theme.line
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: Roost.theme.panelPadding
        anchors.topMargin: 1 + Roost.theme.panelGap
        anchors.bottomMargin: Roost.theme.space
        spacing: Roost.theme.panelGap

        // Whose chat it is and the way back, over the chat of a subagent.
        RowLayout {
            objectName: "chatSubagentHead"
            Layout.fillWidth: true
            visible: root.subagent !== ""
            spacing: Roost.theme.space

            RoostIconButton {
                objectName: "chatSubagentBack"
                iconSize: Math.round(16 * Roost.theme.fontScale)
                tip: "Back to the main chat"
                key: "Esc"
                // Tabler Icons, icons/outline/arrow-left.svg (THIRD_PARTY_LICENSES).
                paths: '<path d="M5 12l14 0"/><path d="M5 12l6 6"/><path d="M5 12l6 -6"/>'
                onClicked: root.closeSubagent()
            }

            Text {
                id: subagentHeadTitle

                objectName: "chatSubagentTitle"
                Layout.fillWidth: true
                text: "Subagent: " + root.oneLine(root.subagentTitle)
                textFormat: Text.PlainText
                elide: Text.ElideRight
                maximumLineCount: 1
                font: Roost.theme.withWeight(Roost.theme.rowFont, Font.DemiBold)
                color: Roost.theme.text
                ToolTip.visible: truncated && subagentTitleHover.hovered
                ToolTip.delay: 600
                ToolTip.text: text

                HoverHandler {
                    id: subagentTitleHover
                }
            }

            // What the session asks is in its own chat, which is not on screen.
            Text {
                objectName: "chatSubagentWaiting"
                visible: root.info !== null && root.stateWord(root.info.state) === "waiting"
                // In a narrow panel the title keeps the half of the line.
                Layout.maximumWidth: parent.width / 2
                elide: Text.ElideRight
                text: "The main chat waits for you"
                font: Roost.theme.metaFont
                color: Roost.theme.attention
            }
        }

        // The runtime instead of the feed: one line, and the way to the page
        // where the person answers it. Not modal, and the keyboard is the
        // person's.
        FocusScope {
            id: lineScope

            objectName: "chatRuntimeLine"
            Layout.fillWidth: true
            Layout.preferredHeight: lineRow.implicitHeight
            visible: root.lineKind !== ""
            focus: !root.feedShown

            RowLayout {
                id: lineRow

                anchors.left: parent.left
                anchors.right: parent.right
                spacing: Roost.theme.panelGap

                Text {
                    objectName: "chatRuntimeText"
                    Layout.fillWidth: true
                    elide: Text.ElideRight
                    maximumLineCount: 1
                    font: Roost.theme.withWeight(Roost.theme.metaFont, Roost.theme.metaFont.weight, true)
                    color: root.noChat ? Roost.theme.textSecondary : root.lineKind === "failed" ? Roost.theme.error : Roost.theme.text
                    text: {
                        const chat = root.chat;
                        if (root.noChat) {
                            return "This agent has no chat.";
                        }
                        if (root.openError !== "") {
                            return "Chat could not start: " + root.oneLine(root.openError);
                        }
                        switch (root.lineKind) {
                        case "consent":
                            return "Chat needs the Claude ACP adapter.";
                        case "declined":
                            return "Chat is off: the Claude ACP adapter is not downloaded.";
                        case "installing":
                            return "Downloading Claude ACP adapter" + (chat.adapterVersion ? " " + root.oneLine(chat.adapterVersion) : "") + "…" + Download.share(chat.downloadBytes, chat.receivedBytes);
                        case "failed":
                            return "Chat could not start: " + root.oneLine(chat ? chat.runtimeProblem : "");
                        default:
                            return "";
                        }
                    }
                }

                // One element that changes its text and its action, so that a
                // change of the runtime does not take the keyboard from it.
                RoostButton {
                    id: linePrimary

                    objectName: "chatLinePrimary"
                    visible: !root.noChat
                    variant: "primary"
                    focus: !root.noChat
                    text: root.openError !== "" ? "Retry" : "Open Settings"
                    onClicked: {
                        if (root.openError !== "") {
                            root.restart();
                        } else {
                            Roost.commands.runByPerson("shell.settings", {
                                "plugin": root.pluginId
                            });
                        }
                    }
                }

                RoostButton {
                    id: lineAnswer

                    objectName: "chatLineAnswer"
                    focus: root.noChat
                    text: "Answer in terminal"
                    onClicked: root.answerInTerminal()
                }
            }
        }

        // Why the session is not read, from `status.problem`.
        Rectangle {
            objectName: "chatProblem"
            Layout.fillWidth: true
            visible: root.feedShown && root.chat.problem !== ""
            implicitHeight: problemText.implicitHeight + 16
            radius: Roost.theme.radiusControl
            color: Roost.theme.problemsBackground

            Text {
                id: problemText

                anchors.fill: parent
                anchors.margins: Roost.theme.space
                text: root.chat ? "This session cannot be read: " + root.oneLine(root.chat.problem) : ""
                wrapMode: Text.Wrap
                font: Roost.theme.metaFont
                color: Roost.theme.problemsText
            }
        }

        Item {
            Layout.fillWidth: true
            Layout.fillHeight: true

            ListView {
                id: feed

                objectName: "chatFeed"
                anchors.fill: parent
                visible: root.feedShown
                clip: true
                boundsBehavior: Flickable.StopAtBounds
                reuseItems: true
                spacing: Roost.theme.rowGap
                model: root.chat
                activeFocusOnTab: true
                keyNavigationEnabled: false
                Accessible.role: Accessible.List
                Accessible.name: "Chat"

                // The place of the first visible item before a page of history
                // comes in above it: row, and how far the view is below its top.
                property int anchorRow: -1
                property real anchorOffset: 0
                property bool pinQueued: false
                // The row at the top of the view; kept when the point falls
                // between two rows.
                property int topRow: 0
                // The column of text, in the middle of the feed: as wide as the feed, up to readableColumns.
                readonly property real column: Math.min(width, root.columnWidth)
                // Where the column starts: the room is the same at both sides.
                readonly property real columnLeft: Math.round((width - column) / 2)

                function updateTopRow() {
                    const row = indexAt(0, contentY + 1);
                    if (row >= 0) {
                        topRow = row;
                    }
                }

                function isAtEnd() {
                    return contentHeight <= height || contentY + height >= contentHeight + originY - 1;
                }

                // A page less the strip that lies over the top of the feed.
                function pageStep() {
                    return height - (pinnedPrompt.visible ? pinnedPrompt.height : 0);
                }

                function scrollBy(dy) {
                    contentY = Math.max(originY, Math.min(Math.max(originY, originY + contentHeight - height), contentY + dy));
                    root.following = isAtEnd();
                    maybeLoadOlder();
                }

                function queuePin() {
                    if (!pinQueued) {
                        pinQueued = true;
                        Qt.callLater(pin);
                    }
                }

                function pin() {
                    pinQueued = false;
                    if (root.following && !moving && !ScrollBar.vertical.pressed) {
                        positionViewAtEnd();
                    }
                }

                property int restoreRow: -1

                function restoreAnchor() {
                    if (restoreRow < 0) {
                        return;
                    }
                    const row = restoreRow;
                    restoreRow = -1;
                    forceLayout();
                    positionViewAtIndex(row, ListView.Beginning);
                    contentY += anchorOffset;
                    maybeLoadOlder();
                }

                function captureAnchor() {
                    anchorRow = indexAt(0, contentY + 1);
                    const item = anchorRow >= 0 ? itemAtIndex(anchorRow) : null;
                    anchorOffset = item ? contentY - item.y : 0;
                }

                // Asks for the page before the first item when the view is near
                // its top, or when everything fits and there is more.
                function maybeLoadOlder() {
                    if (root.chat && root.chat.loaded && root.chat.more && !root.chat.loadingHistory && (contentHeight <= height || (!root.following && contentY - originY < height / 2))) {
                        root.chat.loadOlder();
                    }
                }

                // Keeps the pill or the thought that has the keyboard (Tab) in view; `last`
                // is where what has to be seen ends. When it does not all fit, `item` stays at the top.
                function reveal(item, last = item) {
                    const top = item.mapToItem(feed, 0, 0).y - 4 - (pinnedPrompt.visible ? pinnedPrompt.height : 0);
                    const bottom = last.mapToItem(feed, 0, last.height).y + 4;
                    if (top < 0) {
                        scrollBy(top);
                    } else if (bottom > height) {
                        scrollBy(Math.min(bottom - height, top));
                    }
                }

                // The folded pills and the thoughts take Tab from here, in the order of the rows: left
                // to the focus chain they would be ordered by the delegates' creation,
                // which is not the order of the feed once rows are reused or history
                // comes in above. After the last one Tab goes on to the input.
                // The button of a subagent comes after its pill.
                function stopsOf(row) {
                    const item = itemAtIndex(row);
                    return [item?.foldable === true ? item.pillItem : null, item?.subagentItem ?? null].filter(stop => stop !== null);
                }
                function stopAfter(row, step, current) {
                    const own = stopsOf(row);
                    const at = own.indexOf(current);
                    if (at >= 0 && own[at + step] !== undefined) {
                        return own[at + step];
                    }
                    for (let next = row + step; next >= 0 && next < count; next += step) {
                        const stops = stopsOf(next);
                        if (stops.length > 0) {
                            return stops[step > 0 ? 0 : stops.length - 1];
                        }
                    }
                    return null;
                }
                function stepPill(step, event) {
                    // A key handler accepts by default: what is not taken here goes on to the focus chain.
                    event.accepted = false;
                    const current = Window.activeFocusItem;
                    const row = current === feed ? (step > 0 ? topRow - 1 : -1) : current?.foldRow ?? -2;
                    if (row === -2) {
                        return;
                    }
                    const next = stopAfter(row, step, current);
                    if (next) {
                        next.forceActiveFocus(step > 0 ? Qt.TabFocusReason : Qt.BacktabFocusReason);
                        event.accepted = true;
                    } else if (step < 0 && current !== feed) {
                        // Back from the first pill: to the feed.
                        feed.forceActiveFocus(Qt.BacktabFocusReason);
                        event.accepted = true;
                    }
                }
                Keys.onTabPressed: event => stepPill(1, event)
                Keys.onBacktabPressed: event => stepPill(-1, event)

                Keys.onPressed: event => {
                    if ((event.modifiers & ~Qt.KeypadModifier) !== Qt.NoModifier) {
                        return;
                    }
                    switch (event.key) {
                    case Qt.Key_Up:
                        scrollBy(-metrics.lineSpacing);
                        break;
                    case Qt.Key_Down:
                        scrollBy(metrics.lineSpacing);
                        break;
                    case Qt.Key_PageUp:
                        scrollBy(-pageStep());
                        break;
                    case Qt.Key_PageDown:
                        scrollBy(pageStep());
                        break;
                    case Qt.Key_Home:
                        // Not a scroll by the height: before the rows are
                        // measured it is an estimate, and originY moves.
                        positionViewAtBeginning();
                        root.following = isAtEnd();
                        maybeLoadOlder();
                        break;
                    case Qt.Key_End:
                        scrollBy(contentHeight);
                        break;
                    default:
                        return;
                    }
                    event.accepted = true;
                }

                // Where the view was before the last change of contentY.
                property real lastContentY: 0

                // The end of a swipe or of a press of the scroll bar: `pin` did
                // nothing while it went on.
                function settle() {
                    if (isAtEnd()) {
                        root.following = true;
                    } else if (root.following) {
                        queuePin();
                    }
                    maybeLoadOlder();
                }

                onMovementEnded: settle()
                // The view comes near its top by a drag, a key, or by the
                // delegates replacing their estimated heights.
                onContentYChanged: {
                    updateTopRow();
                    // Qt bounds a trackpad swipe, its momentum too, by the ends the
                    // list estimated at ScrollBegin (qquickflickable.cpp:1205); the
                    // rows made on the way move the real ends.
                    const inBounds = Math.max(originY, Math.min(Math.max(originY, originY + contentHeight - height), contentY));
                    if (moving && Math.abs(contentY - inBounds) > 0.5) {
                        contentY = inBounds;
                        return;
                    }
                    // Only a scroll up stops the following: the end also goes
                    // away from the view when a message comes.
                    const up = contentY < lastContentY;
                    lastContentY = contentY;
                    if (moving || ScrollBar.vertical.pressed) {
                        if (isAtEnd()) {
                            root.following = true;
                        } else if (up) {
                            root.following = false;
                        }
                    }
                    if (!root.following || moving) {
                        maybeLoadOlder();
                    }
                }
                onContentHeightChanged: {
                    updateTopRow();
                    if (root.following) {
                        queuePin();
                    }
                }
                onHeightChanged: {
                    if (root.following) {
                        queuePin();
                    }
                }

                ScrollBar.vertical: ScrollBar {
                    onPressedChanged: {
                        if (!pressed) {
                            feed.settle();
                        }
                    }
                }

                FontMetrics {
                    id: metrics

                    font: Roost.theme.rowFont
                }

                Connections {
                    target: root.chat

                    // A snapshot or a reset: the newest items.
                    function onModelReset() {
                        root.following = true;
                        feed.queuePin();
                        feed.maybeLoadOlder();
                    }

                    function onRowsInserted(parent, first, last) {
                        if (first === 0 && feed.anchorRow >= 0 && root.chat.loaded) {
                            // A page of history: what the person looked at stays
                            // where it was.
                            feed.restoreRow = feed.anchorRow + (last - first + 1);
                            feed.anchorRow = -1;
                            // The view shifts itself for rows above the first
                            // visible one, and when: not here. The place is set
                            // outright once it has, which is right whether it
                            // shifted or not.
                            Qt.callLater(feed.restoreAnchor);
                        } else if (root.following) {
                            feed.queuePin();
                        }
                    }

                    function onLoadedChanged() {
                        feed.maybeLoadOlder();
                    }
                }

                // The dialog that waits for the person is the last item of the
                // feed (ChatDialogCard.qml).
                footer: Item {
                    width: feed.width
                    height: queuedColumn.height + (dialogCard.visible ? dialogCard.height + Roost.theme.panelGap : 0)

                    // The prompts that wait in the queue of Claude Code, which
                    // is busy (`status.queued`): a request bubble marked as
                    // queued, until the message is in the feed.
                    Column {
                        id: queuedColumn

                        width: feed.width

                        Repeater {
                            model: root.chat !== null ? root.chat.queued : []

                            Item {
                                id: queuedRow

                                required property var modelData

                                width: queuedColumn.width
                                height: queuedBubble.height + Roost.theme.panelGap
                                Accessible.role: Accessible.StaticText
                                Accessible.name: "Queued: " + modelData.text

                                Rectangle {
                                    id: queuedBubble

                                    objectName: "chatQueuedBubble"

                                    readonly property real most: (feed.column - 16) * 0.85
                                    readonly property int pad: 4 * Math.max(2, Math.round(codeTextMetrics.height / 8))
                                    y: Roost.theme.panelGap
                                    x: feed.columnLeft + feed.column - 8 - width
                                    width: Math.min(most, Math.max(queuedText.implicitWidth, queuedLabel.implicitWidth) + 2 * pad)
                                    height: queuedText.height + queuedLabel.height + Roost.theme.spaceSmall + 2 * pad
                                    radius: Roost.theme.bubbleRadius
                                    color: Roost.theme.promptBackground

                                    Text {
                                        id: queuedText

                                        objectName: "chatQueuedText"
                                        x: queuedBubble.pad
                                        y: queuedBubble.pad
                                        width: Math.min(implicitWidth, queuedBubble.most - 2 * queuedBubble.pad)
                                        text: root.clip(queuedRow.modelData.text, root.shownTextCharacters)
                                        textFormat: Text.PlainText
                                        wrapMode: Text.Wrap
                                        font: Roost.theme.rowFont
                                        color: Roost.theme.text
                                    }

                                    Text {
                                        id: queuedLabel

                                        objectName: "chatQueuedLabel"
                                        x: queuedBubble.pad
                                        y: queuedBubble.pad + queuedText.height + Roost.theme.spaceSmall
                                        text: "Queued"
                                        font: Roost.theme.smallFont
                                        color: Roost.theme.textMuted
                                    }
                                }
                            }
                        }
                    }

                    ChatDialogCard {
                        id: dialogCard

                        x: feed.columnLeft + 8
                        y: queuedColumn.height + Roost.theme.panelGap
                        width: feed.column - 16
                        dialog: root.chat !== null ? root.chat.dialog : ({})
                        rows: root.diffRows(dialog.diffs, dialog.summary, Infinity)
                        colorOf: kind => root.diffColor(kind)
                        busy: root.answeringDialog
                        error: root.dialogError
                        onAnswered: (dialog, answer) => root.answerDialog(dialog, answer)
                        kept: () => ChatDrafts.card(root.shownDraftKey)
                        onDrafted: state => ChatDrafts.setCard(root.shownDraftKey, state)

                        Connections {
                            target: root

                            function onDraftLoaded() {
                                dialogCard.restore();
                            }
                        }
                        onDialogIdChanged: {
                            // The card takes the keyboard only from a chat that
                            // had it: no focus stealing.
                            if (dialogId !== "" && root.activeFocus) {
                                forceActiveFocus(Qt.OtherFocusReason);
                            }
                            root.dialogError = "";
                        }
                        // The keyboard was in the card (a button or a field) when
                        // the card goes: it goes back to the input, not nowhere.
                        property bool hadKeyboard: false
                        onActiveFocusChanged: if (visible) {
                            hadKeyboard = activeFocus;
                        }
                        onVisibleChanged: {
                            if (visible) {
                                feed.queuePin();
                            } else if (hadKeyboard) {
                                hadKeyboard = false;
                                input.forceActiveFocus(Qt.OtherFocusReason);
                            }
                        }
                    }
                }

                delegate: DelegateChooser {
                    role: "kind"

                    DelegateChoice {
                        roleValue: "user"

                        // A request is a bubble at the right edge of the column.
                        Item {
                            id: userRow

                            required property string text
                            // The local file of the picture of the message;
                            // missing when the backend has no path.
                            required property var imagePath
                            required property var parts
                            required property int index

                            readonly property bool hasImage: typeof imagePath === "string" && imagePath !== ""
                            // The picture could not be read: the text shows in its place.
                            readonly property bool pictureShown: hasImage && userImage.status !== Image.Error
                            // The marks of the pictures went from the text: nothing is left to show.
                            readonly property bool blank: !hasImage && text === ""
                            // The room above a request: a new turn starts.
                            readonly property real gap: index > 0 ? Roost.theme.panelPadding : 0

                            width: ListView.view.width
                            implicitHeight: blank ? 0 : bubble.height + gap

                            Rectangle {
                                id: bubble

                                objectName: "chatRequestBubble"

                                // The text of the column ends at its edge less 8: so does the bubble.
                                readonly property real most: (feed.column - 16) * 0.85
                                // The room around the text grows with the font, on the 4-grid: 8 at the base size.
                                readonly property int pad: 4 * Math.max(2, Math.round(codeTextMetrics.height / 8))
                                y: userRow.gap
                                x: feed.columnLeft + feed.column - 8 - width
                                visible: !userRow.blank
                                // The widest a picture is: the column, and 28 rows.
                                readonly property real pictureMost: Math.min(most, Roost.theme.rowHeight * 28)
                                // A picture fills its bubble; the text has room round it.
                                width: userRow.pictureShown ? userImage.width : Math.min(most, userText.implicitWidth + 2 * pad)
                                height: userRow.pictureShown ? userImage.height : userText.implicitHeight + 2 * pad
                                radius: Roost.theme.bubbleRadius
                                color: Roost.theme.promptBackground

                                // shortcut: the picture is not clipped to the
                                // bubble's rounded corners. QtQuick.Effects
                                // (MultiEffect/OpacityMask), the cheap way to
                                // round an Image, is not in the Linux package
                                // (see src/qml_api/Icon.qml); a square-cut
                                // corner is the tradeoff until there is a
                                // mask that does not need it.
                                Image {
                                    id: userImage

                                    // The size of the file, as it was when it was first read (a decode at a smaller size changes the implicit one).
                                    property size natural: Qt.size(0, 0)
                                    readonly property real naturalWidth: natural.width
                                    readonly property real naturalHeight: natural.height
                                    // The picture as it is, scaled down to the column and to a height, the aspect kept.
                                    readonly property real fit: naturalWidth > 0 ? Math.min(1, bubble.pictureMost / naturalWidth, Roost.theme.rowHeight * 14 / naturalHeight) : 0
                                    objectName: "chatRowImage"
                                    visible: userRow.pictureShown
                                    // A box of the size of a thumbnail until the file is read.
                                    width: naturalWidth > 0 ? naturalWidth * fit : Roost.theme.rowHeight * 3
                                    height: naturalWidth > 0 ? naturalHeight * fit : Roost.theme.rowHeight * 3
                                    asynchronous: true
                                    fillMode: Image.PreserveAspectFit
                                    // A picture bigger than it is shown is decoded at the size it is shown (in device pixels); a smaller one as it is, for a size set up scales it up.
                                    sourceSize: fit > 0 && fit < 1 ? Qt.size(naturalWidth * fit * Screen.devicePixelRatio, naturalHeight * fit * Screen.devicePixelRatio) : Qt.size(0, 0)
                                    // A row that is reused for another file reads its size again.
                                    onSourceChanged: natural = Qt.size(0, 0)
                                    onStatusChanged: {
                                        if (status === Image.Ready && naturalWidth === 0) {
                                            natural = Qt.size(implicitWidth, implicitHeight);
                                        }
                                    }
                                    source: userRow.hasImage ? "file://" + userRow.imagePath.split("/").map(encodeURIComponent).join("/") : ""
                                    // The frame over it is the one node for the assistive technology.
                                    Accessible.ignored: true
                                }

                                // The frame of the picture: 1 px of the border of a control, so a white
                                // screenshot does not melt into the light theme. Square like the picture
                                // (a round frame would leave its corners outside the line). A click opens
                                // the file in the system viewer; the arrow stays (the hand is for links).
                                // Under the mouse a ring of `hoverBackground` shows inside the frame, and
                                // the tooltip says what a click does.
                                Rectangle {
                                    objectName: "chatRowImageFrame"
                                    readonly property bool hovered: imageOpen.containsMouse
                                    anchors.fill: userImage
                                    visible: userRow.pictureShown
                                    color: "transparent"
                                    border.width: 1
                                    border.color: hovered ? Roost.theme.text : Roost.theme.controlBorder
                                    Accessible.role: Accessible.Button
                                    Accessible.name: "Open image"
                                    Accessible.onPressAction: root.openImage(userImage.source)
                                    ToolTip.visible: hovered
                                    ToolTip.delay: 600
                                    ToolTip.text: "Open image"

                                    Rectangle {
                                        objectName: "chatRowImageHover"
                                        anchors.fill: parent
                                        anchors.margins: parent.border.width
                                        visible: parent.hovered
                                        color: "transparent"
                                        border.width: 4
                                        border.color: Roost.theme.hoverBackground
                                    }

                                    MouseArea {
                                        id: imageOpen

                                        objectName: "chatRowImageOpen"
                                        anchors.fill: parent
                                        hoverEnabled: true
                                        onClicked: root.openImage(userImage.source)
                                    }
                                }

                                // The text of the request in parts (the model
                                // gives them): text, a pasted block (an inset)
                                // and a quote (a bar), all plain text.
                                Column {
                                    id: userText

                                    visible: !userRow.pictureShown
                                    x: bubble.pad
                                    y: bubble.pad
                                    spacing: Roost.theme.space

                                    Repeater {
                                        model: userRow.parts

                                        Item {
                                            id: part

                                            required property var modelData
                                            readonly property bool isPasted: modelData.kind === "pasted"
                                            // A pasted block has lines of its own: a paste may be a quote.
                                            readonly property var lines: isPasted ? modelData.parts : [modelData]
                                            // The room round a pasted block and the gap after a quote bar grow with the font, like the bubble.
                                            readonly property real inset: isPasted ? bubble.pad : 0

                                            width: body.width + 2 * inset
                                            height: body.height + 2 * inset

                                            Rectangle {
                                                objectName: "chatPastedBlock"
                                                visible: part.isPasted
                                                anchors.fill: parent
                                                radius: Roost.theme.radiusControl
                                                color: Roost.theme.panelBackground
                                            }

                                            Column {
                                                id: body

                                                x: part.inset
                                                y: part.inset
                                                spacing: part.isPasted ? Roost.theme.spaceSmall : 0

                                                Repeater {
                                                    model: part.lines

                                                    Item {
                                                        id: line

                                                        required property var modelData
                                                        readonly property bool isQuote: modelData.kind === "quote"
                                                        readonly property real inLeft: isQuote ? bubble.pad + Roost.theme.spaceSmall : 0

                                                        width: lineText.width + inLeft
                                                        height: lineText.height

                                                        Rectangle {
                                                            objectName: "chatQuoteBar"
                                                            visible: line.isQuote
                                                            width: Roost.theme.spaceSmall
                                                            height: parent.height
                                                            radius: width / 2
                                                            color: Roost.theme.textMuted
                                                        }

                                                        Text {
                                                            id: lineText

                                                            objectName: "chatRowText"
                                                            x: line.inLeft
                                                            width: Math.min(implicitWidth, bubble.most - 2 * bubble.pad - 2 * part.inset - line.inLeft)
                                                            text: root.clip(line.modelData.text, root.shownTextCharacters)
                                                            textFormat: Text.PlainText
                                                            wrapMode: Text.Wrap
                                                            font: Roost.theme.rowFont
                                                            color: line.isQuote ? Roost.theme.textSecondary : Roost.theme.text
                                                        }
                                                    }
                                                }
                                            }
                                        }
                                    }
                                }
                            }
                        }
                    }

                    DelegateChoice {
                        roleValue: "assistant"

                        Item {
                            id: assistantRow

                            required property string text

                            width: ListView.view.width
                            // The row never grows for the button by the
                            // selection (it is the panel's, over the feed): a
                            // view that follows the end would jump.
                            readonly property real textHeight: assistantText.implicitHeight + 8
                            implicitHeight: textHeight

                            // A pooled row is reused for another message:
                            // its selection goes.
                            ListView.onPooled: assistantText.deselect()

                            // The ring of the message that has the keyboard.
                            Rectangle {
                                objectName: "chatRowRing"
                                x: feed.columnLeft + 2
                                y: 0
                                // The always-on bar lies over the feed's right edge: the ring stops before it.
                                width: Math.min(feed.column, parent.width) - 2 - Math.max(2, feed.contentHeight > feed.height && feed.column >= parent.width ? feed.ScrollBar.vertical.width : 0)
                                height: assistantRow.textHeight
                                visible: assistantText.activeFocus
                                radius: Roost.theme.radiusControl
                                color: "transparent"
                                border.width: Roost.theme.cursorRingWidth
                                border.color: Roost.theme.focus
                            }

                            ChatMarkdownText {
                                id: assistantText

                                objectName: "chatRowText"
                                panel: root
                                field: input
                                markdown: assistantRow.text
                                x: feed.columnLeft + 8
                                y: 4
                                width: feed.column - 16
                            }
                        }
                    }

                    // One muted line with the bulb; with a text it folds and unfolds
                    // as a tool pill does, to the whole thought under the line.
                    DelegateChoice {
                        roleValue: "thinking"

                        Item {
                            id: thinkingRow

                            required property string text
                            required property int index

                            readonly property Item pillItem: thought
                            readonly property bool foldable: text !== ""
                            // As the setting says, until the person folds or unfolds it.
                            property bool unfolded: root.expandThoughts

                            width: ListView.view.width
                            implicitHeight: thought.height + 8 + (thoughtBody.active ? Roost.theme.spaceSmall + thoughtBody.height : 0)

                            // A pooled row is reused for another thought: what the person did to it goes.
                            ListView.onPooled: {
                                leaveTheKeyboard();
                                unfolded = root.expandThoughts;
                            }
                            ListView.onReused: leaveTheKeyboard()

                            Connections {
                                target: root

                                function onExpandThoughtsChanged() {
                                    // The keyboard of a text that goes stays on its line.
                                    if (!root.expandThoughts && thoughtBody.focus) {
                                        thoughtBody.focus = false;
                                        thought.focus = true;
                                    }
                                    thinkingRow.unfolded = root.expandThoughts;
                                }
                            }

                            // The Loader is a focus scope: its own focus is cleared too. The
                            // keyboard moves only when the row has it, not another panel.
                            function leaveTheKeyboard() {
                                const had = thought.activeFocus || thoughtBody.activeFocus;
                                thought.focus = false;
                                thoughtBody.focus = false;
                                if (had) {
                                    feed.forceActiveFocus();
                                }
                            }

                            function toggle() {
                                if (!foldable) {
                                    return;
                                }
                                // The text that goes does not keep the keyboard.
                                if (thoughtBody.activeFocus) {
                                    thought.forceActiveFocus(Qt.OtherFocusReason);
                                } else {
                                    thoughtBody.focus = false;
                                }
                                unfolded = !unfolded;
                                feed.forceLayout();
                                if (unfolded) {
                                    // Twice: the first scroll may bring the pinned prompt over the line.
                                    feed.reveal(thought, thoughtBody);
                                    feed.reveal(thought, thoughtBody);
                                }
                                // The person reads here: what comes later does not pin the view
                                // to the end, until they go there or fold the thought.
                                root.following = !unfolded && feed.isAtEnd();
                            }

                            Item {
                                id: thought

                                readonly property int foldRow: thinkingRow.index
                                readonly property real chevronRoom: thinkingRow.foldable ? Roost.theme.space + Math.round(codeLabelMetrics.height) : 0

                                objectName: "chatThought"
                                x: feed.columnLeft + 8
                                y: 4
                                width: thinkingLine.width + chevronRoom
                                height: thinkingLine.implicitHeight
                                Accessible.role: thinkingRow.foldable ? Accessible.Button : Accessible.StaticText
                                Accessible.name: thinkingText.text
                                Accessible.focusable: thinkingRow.foldable
                                Accessible.expandable: thinkingRow.foldable
                                Accessible.expanded: thinkingRow.unfolded && thinkingRow.foldable
                                // As the pill: the press action only while it can unfold.
                                property bool pressConnected: false
                                function syncPress() {
                                    if (thinkingRow.foldable && !pressConnected) {
                                        Accessible.pressAction.connect(thinkingRow.toggle);
                                        pressConnected = true;
                                    } else if (!thinkingRow.foldable && pressConnected) {
                                        Accessible.pressAction.disconnect(thinkingRow.toggle);
                                        pressConnected = false;
                                    }
                                }
                                Component.onCompleted: syncPress()
                                Connections {
                                    target: thinkingRow

                                    function onFoldableChanged() {
                                        thought.syncPress();
                                    }
                                }
                                Keys.onPressed: event => {
                                    if (thinkingRow.foldable && (event.key === Qt.Key_Return || event.key === Qt.Key_Enter || event.key === Qt.Key_Space) && (event.modifiers & ~Qt.KeypadModifier) === Qt.NoModifier) {
                                        thinkingRow.toggle();
                                        event.accepted = true;
                                    }
                                }
                                onActiveFocusChanged: {
                                    if (activeFocus) {
                                        feed.reveal(thought);
                                    }
                                }

                                RowLayout {
                                    id: thinkingLine

                                    width: Math.min(implicitWidth, feed.column - 16 - thought.chevronRoom)
                                    spacing: Roost.theme.space

                                    Icon {
                                        Layout.alignment: Qt.AlignVCenter
                                        size: Math.round(codeLabelMetrics.height)
                                        color: Roost.theme.textMuted
                                        // Tabler Icons, icons/outline/bulb.svg (THIRD_PARTY_LICENSES).
                                        paths: '<path d="M3 12h1m8 -9v1m8 8h1m-15.4 -6.4l.7 .7m12.1 -.7l-.7 .7"/><path d="M9 16a5 5 0 1 1 6 0a3.5 3.5 0 0 0 -1 3a2 2 0 0 1 -4 0a3.5 3.5 0 0 0 -1 -3"/><path d="M9.7 17l4.6 0"/>'
                                    }

                                    Text {
                                        id: thinkingText

                                        objectName: "chatRowText"
                                        Layout.fillWidth: true
                                        Layout.alignment: Qt.AlignVCenter
                                        // Unfolded, the text is below: the line does not say it twice.
                                        text: !thinkingRow.foldable ? "Thinking…" : thinkingRow.unfolded ? "Thought" : "Thought: " + root.oneLine(root.clip(thinkingRow.text))
                                        textFormat: Text.PlainText
                                        maximumLineCount: 1
                                        elide: Text.ElideRight
                                        font: Roost.theme.metaFont
                                        color: Roost.theme.textMuted
                                    }
                                }

                                Icon {
                                    objectName: "chatThoughtChevron"
                                    x: thinkingLine.width + Roost.theme.space
                                    anchors.verticalCenter: parent.verticalCenter
                                    visible: thinkingRow.foldable
                                    size: Math.round(codeLabelMetrics.height)
                                    color: thoughtClick.containsMouse ? Roost.theme.text : Roost.theme.textMuted
                                    rotation: thinkingRow.unfolded ? 90 : 0
                                    // Tabler Icons, icons/outline/chevron-right.svg (THIRD_PARTY_LICENSES).
                                    paths: '<path d="M9 6l6 6l-6 6"/>'
                                }

                                Rectangle {
                                    objectName: "chatThoughtRing"
                                    anchors.fill: parent
                                    anchors.margins: -2 - Roost.theme.cursorRingWidth
                                    anchors.leftMargin: -Roost.theme.space
                                    anchors.rightMargin: -Roost.theme.space
                                    visible: thought.activeFocus
                                    radius: height / 2
                                    color: "transparent"
                                    border.width: Roost.theme.cursorRingWidth
                                    border.color: Roost.theme.focus
                                }

                                // 24 high for the mouse (21-ui.md) without making the row higher.
                                MouseArea {
                                    id: thoughtClick

                                    anchors.fill: parent
                                    anchors.topMargin: Math.min(0, (parent.height - 24) / 2)
                                    anchors.bottomMargin: anchors.topMargin
                                    enabled: thinkingRow.foldable
                                    hoverEnabled: true
                                    onClicked: thinkingRow.toggle()
                                }
                            }

                            Loader {
                                id: thoughtBody

                                x: feed.columnLeft + 8
                                y: thought.y + thought.height + Roost.theme.spaceSmall
                                width: feed.column - 16
                                active: thinkingRow.unfolded && thinkingRow.foldable
                                sourceComponent: ChatMarkdownText {
                                    objectName: "chatThoughtText"
                                    panel: root
                                    field: input
                                    markdown: thinkingRow.text
                                    row: thinkingRow
                                    color: Roost.theme.textSecondary
                                }
                            }

                            // The ring of the text that has the keyboard (a selection).
                            Rectangle {
                                objectName: "chatThoughtTextRing"
                                x: feed.columnLeft + 2
                                y: thoughtBody.y - 4
                                // As chatRowRing: it stops before the always-on bar.
                                width: Math.min(feed.column, parent.width) - 2 - Math.max(2, feed.contentHeight > feed.height && feed.column >= parent.width ? feed.ScrollBar.vertical.width : 0)
                                height: thoughtBody.height + 8
                                visible: thoughtBody.item?.activeFocus ?? false
                                radius: Roost.theme.radiusControl
                                color: "transparent"
                                border.width: Roost.theme.cursorRingWidth
                                border.color: Roost.theme.focus
                            }
                        }
                    }

                    DelegateChoice {
                        roleValue: "notice"

                        Item {
                            id: noticeRow

                            required property string text
                            required property string level

                            width: ListView.view.width
                            implicitHeight: noticeText.implicitHeight + 8

                            Text {
                                id: noticeText

                                objectName: "chatRowText"
                                x: feed.columnLeft + 8
                                y: 4
                                width: feed.column - 16
                                text: (noticeRow.level === "error" ? "Error: " : "") + root.clip(noticeRow.text, root.shownTextCharacters)
                                textFormat: Text.PlainText
                                wrapMode: Text.Wrap
                                font: Roost.theme.metaFont
                                color: noticeRow.level === "error" ? Roost.theme.error : Roost.theme.textSecondary
                            }
                        }
                    }

                    DelegateChoice {
                        roleValue: "plan"

                        Item {
                            id: planRow

                            // [{content, status}]: the whole plan.
                            required property var entries

                            readonly property int doneCount: entries.filter(entry => entry.status === "completed").length

                            width: ListView.view.width
                            implicitHeight: planCard.height

                            // In the column, as the text is.
                            Rectangle {
                                id: planCard

                                x: feed.columnLeft + 8
                                width: feed.column - 16
                                height: planColumn.implicitHeight + 24
                                radius: Roost.theme.radiusCard
                                color: "transparent"
                                border.width: 1
                                border.color: Roost.theme.line

                                Column {
                                    id: planColumn

                                    x: 16
                                    y: 12
                                    width: parent.width - 32
                                    spacing: Roost.theme.space

                                    Text {
                                        objectName: "chatPlanTitle"
                                        width: parent.width
                                        text: "Plan " + planRow.doneCount + "/" + planRow.entries.length
                                        textFormat: Text.PlainText
                                        font: Roost.theme.groupFont
                                        color: Roost.theme.text
                                    }

                                    Repeater {
                                        model: planRow.entries

                                        Row {
                                            id: planEntry

                                            required property var modelData

                                            objectName: "chatPlanEntry"
                                            // pending, in_progress or completed.
                                            property string entryStatus: modelData.status
                                            property string entryText: modelData.content
                                            readonly property color iconColor: planIcon.color
                                            readonly property real iconSize: planIcon.size

                                            width: planColumn.width
                                            spacing: Roost.theme.space

                                            FontMetrics {
                                                id: planMetrics

                                                font: Roost.theme.rowFont
                                            }

                                            Icon {
                                                id: planIcon

                                                // The height of a line of the entry text.
                                                size: Math.round(planMetrics.height)
                                                color: planEntry.entryStatus === "completed" ? Roost.theme.stateWorking : planEntry.entryStatus === "in_progress" ? Roost.theme.accent : Roost.theme.textSecondary
                                                // Tabler Icons, icons/outline/circle-check.svg, loader-2.svg and square.svg (THIRD_PARTY_LICENSES).
                                                paths: planEntry.entryStatus === "completed" ? '<path d="M3 12a9 9 0 1 0 18 0a9 9 0 0 0 -18 0"/><path d="M9 12l2 2l4 -4"/>' : planEntry.entryStatus === "in_progress" ? '<path d="M12 3a9 9 0 1 0 9 9"/>' : '<path d="M3 5a2 2 0 0 1 2 -2h14a2 2 0 0 1 2 2v14a2 2 0 0 1 -2 2h-14a2 2 0 0 1 -2 -2l0 -14"/>'
                                            }

                                            Text {
                                                width: planEntry.width - planIcon.width - planEntry.spacing
                                                text: root.clip(planEntry.entryText, root.shownTextCharacters)
                                                textFormat: Text.PlainText
                                                wrapMode: Text.Wrap
                                                font: Roost.theme.rowFont
                                                color: planEntry.entryStatus === "pending" ? Roost.theme.textMuted : Roost.theme.text
                                            }
                                        }
                                    }
                                }
                            }
                        }
                    }

                    // A tool is a pill as wide as its content. A failed one, one that
                    // waits for the person and one that runs show their output under
                    // the pill; a successful one is folded, an edit to its counts; a
                    // click, Enter or Space unfolds it (it takes Tab as a button does).
                    DelegateChoice {
                        roleValue: "tool"

                        Item {
                            id: toolRow

                            required property string name
                            required property string title
                            required property string status
                            // Missing until the tool has a result.
                            required property var output
                            required property var diffs
                            required property bool truncated
                            required property int index
                            // For the role `id`, which no property can be named.
                            required property var model

                            readonly property Item pillItem: pill
                            readonly property Item subagentItem: subagentButton.visible ? subagentButton : null
                            readonly property var rows: root.diffRows(diffs, line)
                            readonly property var counts: root.diffCounts(diffs)
                            // What the person has to see, or watch grow: not folded.
                            readonly property bool forcedOpen: status === "failed" || status === "waiting" || status === "pending"
                            readonly property bool hasBody: rows.length > 0 || !!output
                            // Only a pill that has a body and is folded can be unfolded:
                            // the rest is no button (a press on it does nothing).
                            readonly property bool foldable: hasBody && !forcedOpen
                            // The person unfolded it.
                            property bool unfolded: false
                            // The room in the pill grows with the font, on the 4-grid: 12 and 8
                            // beside the icon at the base size, 28 high.
                            readonly property real lineHeight: codeLabelMetrics.height
                            readonly property int padX: 4 * Math.round(lineHeight * 0.2)
                            readonly property int gap: 4 * Math.max(1, Math.round(lineHeight / 8))
                            readonly property int padY: Math.round(lineHeight * 0.4)
                            // The title as the agent gives it starts with the name of the tool
                            // ("Edit a.txt"); the pill shows the name once.
                            readonly property string line: {
                                const one = root.oneLine(title);
                                return one.startsWith(name + " ") ? one.slice(name.length + 1) : one;
                            }
                            // A path gives way at its start, so that the file name stays; a
                            // command at its middle.
                            readonly property bool isPath: line.indexOf("/") >= 0 && !/\s/.test(line)
                            readonly property bool open: forcedOpen || unfolded
                            readonly property string statusWord: status === "pending" ? "running" : status === "completed" ? "" : status
                            readonly property color statusColor: status === "failed" ? Roost.theme.error : status === "waiting" ? Roost.theme.attention : status === "completed" ? Roost.theme.stateWorking : Roost.theme.textSecondary

                            // A pooled row is reused for another tool: it is folded again.
                            ListView.onPooled: {
                                unfolded = false;
                                leaveTheKeyboard();
                            }
                            // The pool keeps the item as it was: a pill that had the keyboard
                            // would have it again for another row.
                            ListView.onReused: leaveTheKeyboard()

                            // The keyboard of a pill that left the view goes to the feed, not
                            // nowhere (nor to the row that took the pill over).
                            function leaveTheKeyboard() {
                                const had = pill.activeFocus || subagentButton.activeFocus;
                                pill.focus = false;
                                subagentButton.focus = false;
                                if (had) {
                                    feed.forceActiveFocus();
                                }
                            }

                            function toggle() {
                                if (foldable) {
                                    unfolded = !unfolded;
                                }
                            }

                            width: ListView.view.width
                            implicitHeight: toolColumn.implicitHeight + 8

                            Column {
                                id: toolColumn

                                x: 8
                                y: 4
                                width: parent.width - 16
                                spacing: Roost.theme.spaceSmall

                                Rectangle {
                                    id: pill

                                    // The widest the pill gets: the column.
                                    readonly property real widest: feed.column - 16

                                    readonly property int foldRow: toolRow.index
                                    objectName: "chatToolPill"
                                    x: feed.columnLeft
                                    width: Math.min(pillRow.implicitWidth + 2 * toolRow.padX, widest)
                                    height: 4 * Math.ceil((toolRow.lineHeight + 2 * toolRow.padY) / 4)
                                    radius: height / 2
                                    color: pillHover.hovered && toolRow.foldable ? Roost.theme.hoverBackground : Roost.theme.surface
                                    border.width: 1
                                    border.color: toolRow.status === "failed" ? Roost.theme.error : toolRow.status === "waiting" ? Roost.theme.attention : Roost.theme.line
                                    // A button only while it can unfold: the keyboard takes it then,
                                    // by Tab of the feed (the pill is not in the focus chain, see the feed).
                                    Accessible.role: toolRow.foldable ? Accessible.Button : Accessible.StaticText
                                    Accessible.name: toolRow.name + " " + toolRow.line + (toolRow.statusWord !== "" ? ", " + toolRow.statusWord : "")
                                    Accessible.focusable: toolRow.foldable
                                    Accessible.expandable: toolRow.foldable
                                    Accessible.expanded: toolRow.open
                                    // The press action is connected only while the pill can
                                    // unfold: a handler of the item makes the action known.
                                    property bool pressConnected: false
                                    function syncPress() {
                                        if (toolRow.foldable && !pressConnected) {
                                            Accessible.pressAction.connect(toolRow.toggle);
                                            pressConnected = true;
                                        } else if (!toolRow.foldable && pressConnected) {
                                            Accessible.pressAction.disconnect(toolRow.toggle);
                                            pressConnected = false;
                                        }
                                    }
                                    Component.onCompleted: syncPress()
                                    Connections {
                                        target: toolRow

                                        function onFoldableChanged() {
                                            pill.syncPress();
                                        }
                                    }
                                    Keys.onPressed: event => {
                                        if (toolRow.foldable && (event.key === Qt.Key_Return || event.key === Qt.Key_Enter || event.key === Qt.Key_Space) && (event.modifiers & ~Qt.KeypadModifier) === Qt.NoModifier) {
                                            toolRow.toggle();
                                            event.accepted = true;
                                        }
                                    }
                                    onActiveFocusChanged: {
                                        if (activeFocus) {
                                            feed.reveal(pill);
                                        }
                                    }
                                    ToolTip.visible: pillHover.hovered
                                    ToolTip.delay: 600
                                    ToolTip.text: toolRow.line

                                    HoverHandler {
                                        id: pillHover
                                    }

                                    // The full text of the title for a path that is cut.
                                    TextMetrics {
                                        id: titleFull

                                        font: Roost.theme.metaFont
                                        text: toolRow.line
                                    }

                                    // What is left of the pill for the title once the rest has its room.
                                    TextMetrics {
                                        id: titleCut

                                        font: Roost.theme.metaFont
                                        text: toolRow.line
                                        elide: toolRow.isPath ? Qt.ElideLeft : Qt.ElideMiddle
                                        // Whole while the pill fits: the measure of the whole text is not the
                                        // width that the elision compares with.
                                        elideWidth: pillRow.implicitWidth + 2 * toolRow.padX <= pill.widest ? 1000000 : Math.max(0, pill.widest - 2 * toolRow.padX - (pillRow.implicitWidth - titleFull.width))
                                    }

                                    RowLayout {
                                        id: pillRow

                                        x: toolRow.padX
                                        width: pill.width - 2 * toolRow.padX
                                        height: pill.height
                                        spacing: toolRow.gap

                                        Icon {
                                            id: statusIcon

                                            Layout.alignment: Qt.AlignVCenter
                                            // A line of the meta text high: grows with the font.
                                            size: Math.round(toolRow.lineHeight)
                                            color: toolRow.statusColor
                                            // Tabler Icons, icons/outline/circle-check.svg, circle-x.svg, alert-triangle.svg and loader-2.svg (THIRD_PARTY_LICENSES).
                                            paths: toolRow.status === "failed" ? '<path d="M3 12a9 9 0 1 0 18 0a9 9 0 1 0 -18 0"/><path d="M10 10l4 4m0 -4l-4 4"/>' : toolRow.status === "waiting" ? '<path d="M12 9v4"/><path d="M10.363 3.591l-8.106 13.534a1.914 1.914 0 0 0 1.636 2.871h16.214a1.914 1.914 0 0 0 1.636 -2.87l-8.106 -13.536a1.914 1.914 0 0 0 -3.274 0z"/><path d="M12 16h.01"/>' : toolRow.status === "completed" ? '<path d="M3 12a9 9 0 1 0 18 0a9 9 0 0 0 -18 0"/><path d="M9 12l2 2l4 -4"/>' : '<path d="M12 3a9 9 0 1 0 9 9"/>'
                                        }

                                        Text {
                                            id: toolName

                                            objectName: "chatToolName"
                                            Layout.alignment: Qt.AlignVCenter
                                            Layout.maximumWidth: feed.column / 2
                                            Layout.minimumWidth: Math.min(implicitWidth, Layout.maximumWidth)
                                            text: toolRow.name
                                            textFormat: Text.PlainText
                                            elide: Text.ElideRight
                                            maximumLineCount: 1
                                            font: Roost.theme.withWeight(Roost.theme.metaFont, Font.DemiBold)
                                            color: Roost.theme.text
                                        }

                                        // The path or the command, in the size of the name. It is cut by
                                        // hand (TextMetrics) to the room the rest leaves, so that the pill
                                        // ends where the text does, not where the elision stopped short.
                                        Text {
                                            id: toolTitle

                                            objectName: "chatToolTitle"
                                            Layout.fillWidth: true
                                            Layout.preferredWidth: titleFull.width
                                            Layout.minimumWidth: 0
                                            Layout.alignment: Qt.AlignVCenter
                                            text: titleCut.elidedText
                                            textFormat: Text.PlainText
                                            maximumLineCount: 1
                                            font: Roost.theme.metaFont
                                            color: Roost.theme.textSecondary
                                            // The title was cut to the room.
                                            property bool truncated: titleCut.elidedText !== toolRow.line
                                        }

                                        Text {
                                            objectName: "chatToolAdded"
                                            Layout.alignment: Qt.AlignVCenter
                                            Layout.minimumWidth: implicitWidth
                                            visible: toolRow.counts.added + toolRow.counts.removed > 0
                                            text: "+" + toolRow.counts.added
                                            font: Roost.theme.metaFont
                                            color: Roost.theme.stateWorking
                                        }

                                        Text {
                                            objectName: "chatToolRemoved"
                                            Layout.alignment: Qt.AlignVCenter
                                            Layout.minimumWidth: implicitWidth
                                            visible: toolRow.counts.added + toolRow.counts.removed > 0
                                            text: "\u2212" + toolRow.counts.removed
                                            font: Roost.theme.metaFont
                                            color: Roost.theme.error
                                        }

                                        // A word, as the colour is not the only carrier.
                                        Text {
                                            objectName: "chatToolStatus"
                                            Layout.alignment: Qt.AlignVCenter
                                            Layout.minimumWidth: implicitWidth
                                            visible: toolRow.statusWord !== ""
                                            text: toolRow.statusWord
                                            font: Roost.theme.metaFont
                                            color: toolRow.statusColor
                                        }

                                        // The sign that the pill unfolds; it turns down when it has.
                                        Icon {
                                            objectName: "chatToolChevron"
                                            Layout.alignment: Qt.AlignVCenter
                                            visible: toolRow.foldable
                                            size: Math.round(toolRow.lineHeight)
                                            color: pillHover.hovered ? Roost.theme.text : Roost.theme.textSecondary
                                            rotation: toolRow.unfolded ? 90 : 0
                                            // Tabler Icons, icons/outline/chevron-right.svg (THIRD_PARTY_LICENSES).
                                            paths: '<path d="M9 6l6 6l-6 6"/>'
                                        }
                                    }

                                    // The ring of the keyboard, outside the pill with a gap of 2.
                                    Rectangle {
                                        objectName: "chatToolRing"
                                        anchors.fill: parent
                                        anchors.margins: -2 - Roost.theme.cursorRingWidth
                                        visible: pill.activeFocus
                                        radius: pill.radius + 2 + Roost.theme.cursorRingWidth
                                        color: "transparent"
                                        border.width: Roost.theme.cursorRingWidth
                                        border.color: Roost.theme.focus
                                    }

                                    MouseArea {
                                        id: pillClick

                                        anchors.fill: parent
                                        enabled: toolRow.foldable
                                        onClicked: toolRow.toggle()
                                    }
                                }

                                Rectangle {
                                    id: toolBody

                                    objectName: "chatToolBody"
                                    height: bodyColumn.implicitHeight + 16
                                    // The same edges as the pill: the column.
                                    x: feed.columnLeft
                                    width: Math.min(parent.width, feed.column - 16)
                                    visible: toolRow.open && toolRow.hasBody
                                    radius: Roost.theme.radiusControl
                                    color: Roost.theme.codeBackground

                                    Column {
                                        id: bodyColumn

                                        x: 8
                                        y: 8
                                        width: parent.width - 16
                                        spacing: Roost.theme.spaceSmall

                                        Column {
                                            width: parent.width
                                            visible: toolRow.rows.length > 0

                                            Repeater {
                                                model: toolRow.rows

                                                Text {
                                                    required property var modelData

                                                    objectName: "chatDiffRow"
                                                    width: bodyColumn.width
                                                    text: modelData.text
                                                    textFormat: Text.PlainText
                                                    wrapMode: Text.WrapAnywhere
                                                    maximumLineCount: 2
                                                    elide: Text.ElideRight
                                                    font: Roost.theme.terminalFont
                                                    color: modelData.kind === "header" ? Roost.theme.textSecondary : root.diffColor(modelData.kind)
                                                }
                                            }
                                        }

                                        Text {
                                            objectName: "chatToolOutput"
                                            width: parent.width
                                            visible: !!toolRow.output
                                            text: root.clip(toolRow.output ?? "")
                                            textFormat: Text.PlainText
                                            wrapMode: Text.WrapAnywhere
                                            maximumLineCount: 12
                                            elide: Text.ElideRight
                                            font: Roost.theme.terminalFont
                                            color: Roost.theme.text
                                        }

                                        Text {
                                            objectName: "chatToolCut"
                                            width: parent.width
                                            visible: !!toolRow.output && toolRow.truncated
                                            text: "(output cut)"
                                            font: Roost.theme.metaFont
                                            color: Roost.theme.textSecondary
                                        }
                                    }
                                }

                                // `Agent` and `Task` start a subagent (07-agent-adapters.md, "Фоновая работа").
                                RoostButton {
                                    id: subagentButton

                                    // Tab takes it from the feed, as the pills.
                                    readonly property int foldRow: toolRow.index
                                    activeFocusOnTab: false
                                    objectName: "chatToolSubagent"
                                    x: feed.columnLeft
                                    visible: toolRow.open && (toolRow.name === "Agent" || toolRow.name === "Task")
                                    text: "Open Subagent Chat"
                                    onClicked: root.openSubagent(toolRow.model.id, toolRow.line)
                                    onActiveFocusChanged: {
                                        if (activeFocus) {
                                            feed.reveal(pill, subagentButton);
                                        }
                                    }
                                    // The call ended and folded under the keyboard.
                                    onVisibleChanged: {
                                        if (!visible && activeFocus && feed.visible) {
                                            feed.forceActiveFocus();
                                        }
                                    }
                                }

                                RoostButton {
                                    objectName: "chatToolAnswer"
                                    x: feed.columnLeft
                                    visible: toolRow.status === "waiting"
                                    text: "Answer in terminal"
                                    onClicked: root.answerInTerminal()
                                }
                            }
                        }
                    }
                }
            }

            // The button by the selection (19-ux.md): a second way to quote
            // it, by the end of the selection, next to the mouse click that
            // made it. One for the panel, over the feed and not in a row, so
            // no row grows for it. It comes right after the feed in the order
            // of Tab. Below the end of the selection; above its start when
            // there is no room below; kept inside the feed; gone while the
            // selection is out of view.
            RoostButton {
                id: quoteButton

                objectName: "chatQuoteButton"
                text: "Quote"
                z: 3
                visible: root.inputShown && place !== null
                x: place === null ? 0 : place.x
                y: place === null ? 0 : place.y
                onClicked: root.quoteSelection(root.quoteSource)

                // {x, y} in the feed's parent. The reads of contentY and of
                // the row are what makes the binding follow a scroll.
                readonly property var place: {
                    const source = root.quoteSource;
                    if (source === null || source.selectedText === "" || !source.parent) {
                        return null;
                    }
                    feed.contentY;
                    source.row.y;
                    const end = source.cursorRectangle;
                    const bottom = source.mapToItem(feed.parent, end.x, end.y + end.height);
                    const top = source.mapToItem(feed.parent, end.x, end.y);
                    if (bottom.y <= 0 || top.y >= feed.parent.height) {
                        return null;
                    }
                    const start = source.mapToItem(feed.parent, 0, source.positionToRectangle(source.selectionStart).y);
                    let y = bottom.y + 4;
                    if (y + height > feed.parent.height) {
                        y = start.y - height - 4;
                    }
                    return {
                        "x": Math.max(0, Math.min(top.x, feed.parent.width - width)),
                        "y": Math.max(0, Math.min(y, feed.parent.height - height))
                    };
                }
            }

            // The room beside the column, up to the scroll bar, for the window
            // of the running subagents (ChatWork.qml).
            Item {
                id: beside

                readonly property bool roomy: feed.visible && width >= Math.round(180 * Roost.theme.fontScale)

                // Clear of the ring of the feed.
                anchors.top: parent.top
                anchors.topMargin: Roost.theme.space
                anchors.bottom: parent.bottom
                anchors.bottomMargin: Roost.theme.space
                x: feed.columnLeft + feed.column + Roost.theme.space
                width: Math.min(Math.round(320 * Roost.theme.fontScale), feed.width - x - 16)
            }

            // The panel's colour under the strip, so that the feed does not show
            // through the corners the rounded strip leaves.
            Rectangle {
                objectName: "chatPinnedBacking"
                x: pinnedPrompt.x
                width: pinnedPrompt.width
                height: pinnedPrompt.height
                visible: pinnedPrompt.visible
                color: Roost.theme.panelBackground
            }

            // The last prompt of the user, once it has scrolled out above the
            // feed. A click scrolls to it; the strip does not take the keyboard.
            // It is declared before the ring, so the ring stays over its edge,
            // and it leaves the scroll bar free.
            Rectangle {
                id: pinnedPrompt

                objectName: "chatPinnedPrompt"
                anchors.top: parent.top
                // In the column, between the edges of the text and of the bubble.
                x: feed.columnLeft + 8
                width: feed.column - 16
                height: pinnedText.implicitHeight + 16
                visible: feed.visible && !!root.chat && root.chat.lastUserRow >= 0 && pinnedText.text !== "" && feed.topRow > root.chat.lastUserRow && feed.height > 2 * height
                radius: Roost.theme.bubbleRadius
                color: Roost.theme.promptBackground
                border.width: 1
                border.color: Roost.theme.line
                Accessible.role: Accessible.Button
                Accessible.name: "Your last message: " + pinnedText.text
                Accessible.onPressAction: scrollTo()

                function scrollTo() {
                    feed.positionViewAtIndex(root.chat.lastUserRow, ListView.Beginning);
                    root.following = feed.isAtEnd();
                    feed.maybeLoadOlder();
                }

                Text {
                    id: pinnedText

                    objectName: "chatPinnedPromptText"
                    x: 8
                    y: 8
                    width: parent.width - 16
                    text: root.chat ? root.oneLine(root.clip(root.chat.lastUserShown.trim(), 400)).trim() : ""
                    textFormat: Text.PlainText
                    wrapMode: Text.Wrap
                    maximumLineCount: 2
                    elide: Text.ElideRight
                    font: Roost.theme.rowFont
                    color: Roost.theme.text
                }

                MouseArea {
                    id: pinnedMouse

                    anchors.fill: parent
                    onClicked: pinnedPrompt.scrollTo()
                }
            }

            // The way to the end of the feed for the mouse (End is the
            // keyboard's): a round button in the middle of the column, shown
            // while the view is away from the end. A click scrolls there and
            // the feed follows new items again. It does not take the
            // keyboard, so the input keeps it. It lies over the last visible
            // line, as in chat apps.
            RoostIconButton {
                id: toEndButton

                objectName: "chatToEnd"
                iconSize: Math.round(16 * Roost.theme.fontScale)
                tip: "Latest"
                round: true
                variant: "normal"
                // It lies over code blocks: `line` is lost on them in the dark theme.
                frameColor: Roost.theme.controlBorder
                focusPolicy: Qt.NoFocus
                z: 2
                x: feed.columnLeft + Math.round((feed.column - width) / 2)
                anchors.bottom: parent.bottom
                anchors.bottomMargin: Roost.theme.space
                // Tabler Icons, icons/outline/arrow-down.svg (THIRD_PARTY_LICENSES).
                paths: '<path d="M12 5l0 14"/><path d="M18 13l-6 6"/><path d="M6 13l6 6"/>'
                // Not while following: the content grows before the pin is
                // queued, and the button would flip on and off on every delta.
                visible: feed.visible && !root.following && !feed.isAtEnd()
                onClicked: {
                    root.following = true;
                    feed.positionViewAtEnd();
                    feed.queuePin();
                }
            }

            // The ring of the feed that has the keyboard, inside its edge.
            Rectangle {
                objectName: "chatFeedRing"
                anchors.fill: feed
                visible: feed.visible && Window.activeFocusItem === feed
                radius: Roost.theme.radiusControl
                color: "transparent"
                border.width: Roost.theme.cursorRingWidth
                border.color: Roost.theme.focus
            }

            Label {
                objectName: "chatLoading"
                anchors.centerIn: parent
                visible: root.feedShown && (!root.chat.loaded || feed.count === 0)
                text: root.chat && root.chat.loaded ? "No messages yet." : "Loading chat…"
                font: Roost.theme.metaFont
                color: Roost.theme.textMuted
            }
        }

        // The state of the session, and the way to answer it in the terminal.
        RowLayout {
            objectName: "chatStateLine"
            Layout.fillWidth: true
            Layout.maximumWidth: root.columnWidth - 16
            Layout.leftMargin: Roost.theme.space
            Layout.rightMargin: Roost.theme.space
            Layout.alignment: Qt.AlignHCenter
            visible: root.feedShown && root.stateText !== ""
            spacing: Roost.theme.rowGap * 2

            // The turn runs: the mark of it before the word.
            Icon {
                objectName: "chatStateIcon"
                visible: root.state === "working"
                size: Math.round(16 * Roost.theme.fontScale)
                color: Roost.theme.stateWorking
                // Tabler Icons, icons/outline/loader-2.svg (THIRD_PARTY_LICENSES).
                paths: '<path d="M12 3a9 9 0 1 0 9 9"/>'
            }

            Text {
                objectName: "chatStateText"
                Layout.fillWidth: true
                text: root.stateText
                elide: Text.ElideRight
                maximumLineCount: 1
                font: Roost.theme.metaFont
                color: root.state === "blocked" ? Roost.theme.attention : root.state === "failed" ? Roost.theme.error : Roost.theme.textSecondary
            }

            RoostButton {
                objectName: "chatStateAnswer"
                visible: root.state === "blocked"
                text: "Answer in terminal"
                onClicked: root.answerInTerminal()
            }
        }

        Text {
            objectName: "chatActionError"
            Layout.fillWidth: true
            visible: root.actionError !== ""
            text: root.actionError
            wrapMode: Text.Wrap
            font: Roost.theme.metaFont
            color: Roost.theme.error
        }

        Flow {
            objectName: "chatImages"
            Layout.fillWidth: true
            Layout.maximumWidth: root.columnWidth - 16
            Layout.leftMargin: Roost.theme.space
            Layout.rightMargin: Roost.theme.space
            Layout.alignment: Qt.AlignHCenter
            visible: root.inputShown && root.images.length > 0
            spacing: Roost.theme.rowGap

            Repeater {
                model: root.images

                delegate: Item {
                    id: thumb

                    required property var modelData
                    required property int index

                    readonly property real box: Roost.theme.rowHeight * 2

                    objectName: "chatImage"
                    // The remove button sits on the top right corner of the picture, half over it.
                    width: picture.width + remove.width / 2
                    height: picture.height + remove.height / 2

                    Image {
                        id: picture

                        objectName: "chatImagePicture"
                        x: 0
                        y: remove.height / 2
                        // The size of what is drawn: up to a box high and two boxes wide, the aspect kept (the frame follows it).
                        readonly property real aspect: status === Image.Ready && implicitHeight > 0 ? implicitWidth / implicitHeight : 1
                        width: Math.min(thumb.box * 2, thumb.box * aspect)
                        height: width / aspect
                        fillMode: Image.PreserveAspectFit
                        sourceSize.height: thumb.box * 2
                        source: "data:" + thumb.modelData.mime + ";base64," + thumb.modelData.data
                        Accessible.name: "Pasted image " + (thumb.index + 1) + " of " + root.images.length
                    }

                    // The frame of the picture, as in a sent message.
                    Rectangle {
                        objectName: "chatImageFrame"
                        x: picture.x
                        y: picture.y
                        width: picture.width
                        height: picture.height
                        color: "transparent"
                        border.width: 1
                        border.color: Roost.theme.controlBorder
                    }

                    RoostIconButton {
                        id: remove

                        objectName: "chatImageRemove"
                        x: thumb.width - width
                        y: 0
                        // Over the picture: with the fill and the border.
                        variant: "normal"
                        tip: "Remove image"
                        // Tabler Icons, icons/outline/x.svg (THIRD_PARTY_LICENSES).
                        paths: '<path d="M18 6l-12 12"/><path d="M6 6l12 12"/>'
                        onClicked: root.removeImage(thumb.index)
                    }
                }
            }
        }

        // The input: one rounded field in the column of the feed, with Stop
        // and Send inside its right edge. It ends where the text above it
        // ends (8 inside the column), not at the column's edge.
        FocusScope {
            id: inputScope

            Layout.fillWidth: true
            Layout.maximumWidth: root.columnWidth - 16
            Layout.leftMargin: Roost.theme.space
            Layout.rightMargin: Roost.theme.space
            Layout.alignment: Qt.AlignHCenter
            Layout.preferredHeight: field.implicitHeight
            visible: root.inputShown
            focus: root.inputShown

            Rectangle {
                id: field

                objectName: "chatInputField"
                // The buttons sit as far from the frame on every side, at any
                // font: the ring of a focused button (2 + cursorRingWidth out),
                // the 1 px frame and a pixel of air.
                readonly property real inset: 2 + Roost.theme.cursorRingWidth + 2

                anchors.fill: parent
                implicitHeight: Math.max(Roost.theme.fieldHeight, inputRow.implicitHeight + 2 * inset)
                radius: Roost.theme.bubbleRadius
                color: Roost.theme.inputBackground
                border.width: input.activeFocus ? Roost.theme.cursorRingWidth : 1
                border.color: input.activeFocus ? Roost.theme.focus : Roost.theme.controlBorder

                // The slash commands and skills for the name after `/`; the
                // keys stay in the input (Keys of `input`), the list never
                // takes the focus.
                SuggestionPopup {
                    id: slashPopup

                    objectName: "chatSlashSuggestions"
                    parent: field
                    model: root.slashMatches
                    textRole: "name"
                    detailRole: "description"
                    namePrefix: "/"
                    // The answer of the agent comes when the commands of the
                    // cards are already shown.
                    keepsChosen: true
                    visible: root.slashShown
                    onPicked: name => {
                        input.text = "/" + name + " ";
                        input.cursorPosition = input.length;
                    }
                }

                RowLayout {
                    id: inputRow

                    anchors.fill: parent
                    anchors.topMargin: field.inset
                    anchors.bottomMargin: field.inset
                    anchors.rightMargin: field.inset
                    spacing: Roost.theme.rowGap * 2

                    ScrollView {
                        focus: true
                        ScrollBar.vertical: ScrollBar {}
                        Layout.fillWidth: true
                        Layout.preferredHeight: Math.min(input.implicitHeight, 120)
                        Layout.alignment: Qt.AlignVCenter

                        TextArea {
                            id: input

                            objectName: "chatInput"
                            focus: true

                            // Edit > Paste of the window menu (Main.qml, editText):
                            // a picture on the clipboard as with the key, else text.
                            function pasteFromMenu() {
                                if (ChatClipboard.hasImage()) {
                                    root.pasteImage();
                                } else {
                                    paste();
                                }
                            }
                            wrapMode: TextEdit.Wrap
                            placeholderText: root.dialogOpen ? root.dialogText : "Message"
                            leftPadding: 12
                            rightPadding: Roost.theme.spaceSmall
                            topPadding: Roost.theme.space
                            bottomPadding: Roost.theme.space
                            font: Roost.theme.uiFont
                            color: Roost.theme.text
                            placeholderTextColor: Roost.theme.textMuted
                            selectionColor: Roost.theme.selection
                            selectedTextColor: Roost.theme.textStrong
                            Accessible.name: "Message"

                            // The frame is the field's.
                            background: null

                            onTextChanged: {
                                if (!root.loadingDraft && root.shownDraftKey !== "") {
                                    ChatDrafts.setText(root.shownDraftKey, text, root);
                                }
                                root.slashEdited();
                            }

                            // Tab leaves the field (a TextArea would type a tab);
                            // with a command chosen in the list it takes it.
                            Keys.onTabPressed: event => {
                                if (root.slashShown && slashPopup.currentIndex >= 0) {
                                    slashPopup.pick();
                                    event.accepted = true;
                                    return;
                                }
                                nextItemInFocusChain(true).forceActiveFocus(Qt.TabFocusReason);
                                event.accepted = true;
                            }
                            Keys.onBacktabPressed: event => {
                                nextItemInFocusChain(false).forceActiveFocus(Qt.BacktabFocusReason);
                                event.accepted = true;
                            }

                            Keys.onPressed: event => {
                                if (input.inputMethodComposing) {
                                    return;
                                }
                                const plain = (event.modifiers & ~Qt.KeypadModifier) === Qt.NoModifier;
                                if (root.slashShown && plain && (event.key === Qt.Key_Up || event.key === Qt.Key_Down)) {
                                    slashPopup.move(event.key === Qt.Key_Down ? 1 : -1);
                                    event.accepted = true;
                                } else if (root.slashShown && plain && event.key === Qt.Key_Escape) {
                                    root.slashClosed = true;
                                    event.accepted = true;
                                } else if ((event.key === Qt.Key_Return || event.key === Qt.Key_Enter) && root.slashShown && slashPopup.currentIndex >= 0 && !(event.modifiers & Qt.ShiftModifier)) {
                                    slashPopup.pick();
                                    event.accepted = true;
                                } else if ((event.key === Qt.Key_Return || event.key === Qt.Key_Enter) && !(event.modifiers & Qt.ShiftModifier)) {
                                    root.send();
                                    event.accepted = true;
                                } else if ((event.matches(StandardKey.Paste) || (Qt.platform.os === "linux" && event.key === Qt.Key_V && (event.modifiers & ~Qt.KeypadModifier) === (Qt.ControlModifier | Qt.ShiftModifier))) && ChatClipboard.hasImage()) {
                                    root.pasteImage();
                                    event.accepted = true;
                                } else if ((event.key === Qt.Key_PageUp || event.key === Qt.Key_PageDown) && (event.modifiers & ~Qt.KeypadModifier) === Qt.NoModifier) {
                                    feed.scrollBy(event.key === Qt.Key_PageUp ? -feed.pageStep() : feed.pageStep());
                                    event.accepted = true;
                                }
                            }
                        }
                    }

                    // Only while a turn runs: nothing to stop otherwise.
                    RoostIconButton {
                        id: interruptButton

                        objectName: "chatInterrupt"
                        iconSize: Math.round(16 * Roost.theme.fontScale)
                        Layout.alignment: Qt.AlignVCenter
                        visible: root.canInterrupt
                        tip: "Interrupt"
                        // Tabler Icons, icons/outline/square.svg (THIRD_PARTY_LICENSES).
                        paths: '<path d="M3 5a2 2 0 0 1 2 -2h14a2 2 0 0 1 2 2v14a2 2 0 0 1 -2 2h-14a2 2 0 0 1 -2 -2z"/>'
                        enabled: root.canInterrupt
                        onClicked: root.interrupt()
                        // Qt takes the keyboard from a button that turns off
                        // under it (the text was sent, the state changed): it
                        // goes back to the input, not to nowhere.
                        onActiveFocusChanged: {
                            if (!activeFocus && !enabled) {
                                Qt.callLater(() => input.forceActiveFocus());
                            }
                        }
                    }

                    RoostIconButton {
                        id: sendButton

                        objectName: "chatSend"
                        iconSize: Math.round(16 * Roost.theme.fontScale)
                        Layout.alignment: Qt.AlignVCenter
                        variant: "primary"
                        round: true
                        tip: root.sending ? "Sending…" : "Send"
                        // Tabler Icons, icons/outline/arrow-up.svg (THIRD_PARTY_LICENSES).
                        paths: '<path d="M12 5l0 14"/><path d="M18 11l-6 -6"/><path d="M6 11l6 -6"/>'
                        enabled: root.canSend
                        onClicked: root.send()
                        // As the Interrupt button above.
                        onActiveFocusChanged: {
                            if (!activeFocus && !enabled) {
                                Qt.callLater(() => input.forceActiveFocus());
                            }
                        }
                    }
                }
            }
        }

        // The bar of the session under the input: the mode, the model, the
        // running work, the context and the plan limits (ChatBar.qml).
        ChatBar {
            id: bar

            chat: root.chat
            categoriesRefusal: root.categoriesRefusal
            visible: root.chat !== null && root.feedShown && shownAny
            Layout.fillWidth: true
            Layout.minimumWidth: 0
            // Not its implicit width: that follows `level`, which follows the
            // width.
            Layout.preferredWidth: 0
            // In the column of the field, with the same edges.
            Layout.maximumWidth: root.columnWidth - 16
            Layout.leftMargin: Roost.theme.space
            Layout.rightMargin: Roost.theme.space
            // 8 under the field, room for the ring of a button: the spacing of
            // the column is 12.
            Layout.topMargin: -Roost.theme.spaceSmall
            Layout.alignment: Qt.AlignHCenter
            side: beside
            sideRoom: beside.roomy
            onCallRequested: id => root.showCall(id)
            onSubagentRequested: (id, title) => root.openSubagent(id, title)
            dialogOpen: root.dialogOpen
            compactable: root.inputShown
            onCompactRequested: root.typeCommand("/compact")
            onTerminalRequested: root.answerInTerminal()
            onFocusReturned: root.focusInput()
        }

        // The status line of Claude Code under the bar, with its setting on.
        ChatStatusLine {
            id: statusLine

            chat: root.inputShown && root.claudeStatusLine ? root.chat : null
            active: root.inputShown && root.claudeStatusLine
            room: Math.min(root.width - 2 * Roost.theme.panelPadding - 2 * Roost.theme.space, root.columnWidth - 16)
            Layout.fillWidth: true
            Layout.maximumWidth: root.columnWidth - 16
            Layout.leftMargin: Roost.theme.space
            Layout.rightMargin: Roost.theme.space
            Layout.alignment: Qt.AlignHCenter
            onColumnsRequested: columns => root.sendColumns(columns)
            onFocusReturned: root.focusInput()
            onTextTyped: text => {
                input.forceActiveFocus();
                input.insert(input.cursorPosition, text);
            }
        }
    }
}
