import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Roost.Api
import "AdapterDownload.js" as Download

// The settings page of the chat plugin (contributes.settings, design.md §5).
//
// Above, the section "Claude ACP adapter": the consent to download the adapter
// that reads Claude sessions, the progress of the download with Cancel, and
// Retry after a failure. The state is the `runtime` of the agent's backend: the
// page reads it with `claude.chat.runtime` when it is first shown (not when it
// is made: the window makes its pages at its first show, and a read may start
// a download), again after `session.adapterStarted` of claude and after a
// reconnect, and follows the event `claude.chat.runtime`. The panel chat.view
// shows one line of it and sends the person here. No plugin claude, no section.
//
// Then "Dialogs": the plugin `roost` of Claude Code with a PermissionRequest
// hook, which lets the chat answer the permission, question and plan dialogs of
// a session (07-agent-adapters.md, "Диалоги в чате"). Install and Remove run
// only on a click; the state is read from `claude plugin list` through the
// backend (`claude.chat.dialogPlugin`) when the page is first shown, never
// assumed.
//
// Then "Limits": the status line relay (ADR 017), which lets the chat show the
// 5-hour and weekly limits when roost cannot read them. Turn On and Turn Off run
// only on a click, with no confirmation (Turn Off puts the command back); the
// state is read from `settings.json` through the backend
// (`claude.chat.limitsRelay`) each time the page is shown and again after
// each action, never assumed: until the first answer the group is not shown.
//
// Below, three switches, off by default. The first picks what a session opens in,
// the agent's own TUI or the panel chat.view: the window reads the value and
// swaps the view of the terminal slot of the default layout (roost/shell.cpp).
// The second unfolds every thought of the feed; the panel reads it. The third
// shows Claude Code's own status line under the chat; the panel reads it, and
// with it off the command is not run.
//
// The page reads and writes the document of its plugin: `settings.openInChat`,
// `settings.expandThoughts` and `settings.claudeStatusLine` are the user's,
// each written here with one store.patch. The page follows store.changed.
Item {
    id: root

    // Set by the window before Component.onCompleted.
    property string pluginId

    implicitHeight: column.implicitHeight
    Layout.minimumWidth: Math.max(adapterSection.leastWidth, dialogsSection.leastWidth, limitsSection.leastWidth, sessionsSection.leastWidth)

    // shortcut: only claude has a reader to download; when a second agent has
    // one, the page walks the agents with the capability chat of plugins.list.
    readonly property string agent: "claude"
    // The last runtime, {state, adapterVersion, downloadBytes, receivedBytes,
    // problem}, or null: not read yet, or the command refused.
    property var runtime: null
    // Read once the page was shown; the later reads follow the events.
    property bool asked: false
    // Why the last `setup` failed.
    property string setupError: ""
    // Counts reads: the answer of an earlier one is dropped.
    property int generation: 0
    // A `setup` is sent and its event has not come: a second press (a double
    // click, a double Enter) is the same answer, not a new one.
    property bool answering: false

    // The state of the plugin of the dialogs: "installed", "stale" (installed, its
    // helper is gone or out of date), "absent", or ""
    // while it is not read or could not be.
    property string dialogState: ""
    // Install or Remove is running.
    property bool dialogBusy: false
    // Why the last read, Install or Remove failed or was incomplete.
    property string dialogError: ""
    // Counts the runs: the answer of an earlier one is dropped.
    property int dialogGeneration: 0

    // The relay of the status line: "on", "off", or "" while it is not read or
    // could not be.
    property string limitsState: ""
    // The person has a status line of their own (not the empty one the relay made).
    property bool limitsHasCommand: true
    // "install" or "remove" while it runs, else "".
    property string limitsBusy: ""
    // Why the last read, Turn On or Turn Off failed; stays until the next action.
    property string limitsError: ""
    // settings.json is not valid JSON: nothing can be changed until it is fixed.
    property bool limitsBroken: false
    // Counts the runs: the answer of an earlier one is dropped.
    property int limitsGeneration: 0

    readonly property string runtimeState: runtime && typeof runtime.state === "string" ? runtime.state : ""
    readonly property bool known: ["consent", "declined", "installing", "failed", "ready"].indexOf(runtimeState) >= 0

    function errorText(error) {
        return error && error.message ? String(error.message) : "failed";
    }

    function oneLine(text) {
        return String(text).replace(/[\u0000-\u001f\u007f-\u009f\s]/g, " ");
    }

    // What had the keyboard while the window was the active one. An inactive
    // window has no `activeFocus` anywhere, and `focus` of an item stays true
    // after the keyboard went to the list, so the last holder is kept here.
    property Item lastKeyboard: null

    // The keyboard is on the item, or would be: the window is not the active
    // one (the person is in another), and the item had it when it was.
    function hasKeyboard(item) {
        return item.activeFocus || (!Window.active && lastKeyboard === item);
    }

    function megabytes(bytes) {
        return typeof bytes === "number" && bytes > 0 ? " (" + Math.floor(bytes / 1000000) + "\u00a0MB)" : "";
    }

    function version(runtime) {
        return runtime.adapterVersion ? " " + oneLine(runtime.adapterVersion) : "";
    }

    function adapterText(runtime) {
        switch (runtime.state) {
        case "consent":
            return "Chat reads Claude sessions with the Claude ACP adapter. roost downloads it once from GitHub" + megabytes(runtime.downloadBytes) + ". The terminal works without it.";
        case "declined":
            return "Not downloaded: the chat of Claude sessions is off. The terminal works as before.";
        case "installing":
            return "Downloading Claude ACP adapter" + version(runtime) + "…" + Download.share(runtime.downloadBytes, runtime.receivedBytes);
        case "failed":
            return "Chat could not start: " + oneLine(runtime.problem ?? "");
        default:
            return "Claude ACP adapter" + version(runtime) + " is installed.";
        }
    }

    // Asks for the runtime. A refusal (no plugin claude, the backend is down)
    // leaves the page without the section.
    function readRuntime() {
        if (Roost.commands === null || !Roost.connected) {
            return;
        }
        const mine = ++generation;
        Roost.commands.run(agent + ".chat.runtime", {}, (error, result) => {
            if (mine === generation) {
                answering = false;
                runtime = error || typeof result !== "object" ? null : result;
            }
        });
    }

    // action: status, install or remove. The result is the state read back from
    // `claude plugin list`; a `problem` in it is a step that failed.
    function runDialogPlugin(action) {
        if (Roost.commands === null || !Roost.connected || (dialogBusy && action !== "status")) {
            return;
        }
        const mine = ++dialogGeneration;
        dialogBusy = action !== "status";
        if (action !== "status") {
            dialogError = "";
        }
        Roost.commands.run(agent + ".chat.dialogPlugin", {
            "action": action
        }, (error, result) => {
            if (mine !== dialogGeneration) {
                return;
            }
            dialogBusy = false;
            if (error) {
                dialogState = "";
                dialogError = errorText(error);
            } else if (result && typeof result.state === "string") {
                dialogState = result.state;
                dialogError = result.problem ? String(result.problem) : "";
            }
            if (dialogError !== "") {
                Accessible.announce(dialogError, Accessible.Assertive);
            }
        });
    }

    // action: status, install or remove. The result is the state read back
    // from settings.json.
    function runLimitsRelay(action) {
        if (Roost.commands === null || !Roost.connected || (limitsBusy !== "" && action !== "status") || (action !== "status" && (limitsState === "" || limitsBroken))) {
            return;
        }
        const mine = ++limitsGeneration;
        if (action === "status") {
            // The answer of a Turn On or Turn Off still to come is dropped; until
            // this one comes, what was known stays on the page.
            limitsBusy = "";
        } else {
            limitsBusy = action;
            limitsError = "";
        }
        Roost.commands.run(agent + ".chat.limitsRelay", {
            "action": action
        }, (error, result) => {
            if (mine !== limitsGeneration) {
                return;
            }
            limitsBusy = "";
            if (error || !result || (result.state !== "on" && result.state !== "off")) {
                const reason = oneLine(errorText(error));
                limitsBroken = error?.data?.reason === "invalidJson";
                limitsError = (action === "status" ? "Could not check the status line: " : action === "install" ? "Could not turn on: " : "Could not turn off: ") + reason + (limitsBroken ? "; fix the file, then Check Again" : "");
                if (action === "status") {
                    limitsState = "";
                }
            } else {
                limitsBroken = false;
                limitsError = "";
                limitsState = result.state;
                limitsHasCommand = result.hasCommand !== false;
            }
            if (limitsError !== "") {
                Accessible.announce(limitsError, Accessible.Assertive);
            }
        });
    }

    function limitsHelp() {
        const on = limitsState === "on";
        const what = (on ? "On. " : "Off. ") + "Shows 5-hour and weekly limits in the chat when roost cannot read them, as with a setup-token login. Edits the status line command in ~/.claude/settings.json so Claude Code also passes its input to roost";
        // With no status line of their own there is nothing that looks the same or comes back.
        if (limitsHasCommand) {
            return what + "; your status line looks the same. Turn Off restores the command.";
        }
        return what + (on ? ". Claude Code's status line is empty and hides some of its footer hints until you turn this off." : ". Turning this on adds an empty status line, which hides some of Claude Code's footer hints.");
    }

    // On a window, and shown: an item with no parent counts as visible, and the
    // window puts the page in its place only after it is made. With a query
    // the settings window shows all pages (`visible`) and collapses those with
    // no result: its host says `searchShown`.
    readonly property bool onScreen: visible && Window.window !== null && (parent?.searchShown ?? true)

    // The first show reads all; the later ones keep what the events brought,
    // but settings.json is read again: the person edits it outside (`/statusline`).
    function shown() {
        if (!onScreen) {
            return;
        }
        if (!asked) {
            asked = true;
            readRuntime();
            runDialogPlugin("status");
        }
        runLimitsRelay("status");
    }

    // Not at once: the window sets the page into its place while it is made,
    // and the page is visible for that moment, whatever category is shown.
    onOnScreenChanged: Qt.callLater(shown)

    // An event of the runtime: the keyboard is moved before the button that
    // has it goes, and a failure or the end of the download is announced.
    function applyRuntime(payload) {
        if (typeof payload !== "object" || payload === null) {
            return;
        }
        const before = runtimeState;
        const next = typeof payload.state === "string" ? payload.state : "";
        // One rule: a button that goes away hands the keyboard on before it
        // goes, in an inactive window too (no window is activated by it). To
        // the switch, never to Download: Enter on the switch does nothing, and
        // a second Enter on a refusal or a Cancel must not start a download.
        if ((next === "ready" && [adapterPrimary, adapterCancel, adapterDecline].some(hasKeyboard)) || (next !== "installing" && hasKeyboard(adapterCancel)) || (next !== "consent" && hasKeyboard(adapterDecline))) {
            openSwitch.forceActiveFocus(Qt.TabFocusReason);
        }
        generation++;
        answering = false;
        runtime = payload;
        if (asked && next !== before) {
            if (next === "failed") {
                Accessible.announce(adapterText(payload), Accessible.Assertive);
            } else if (next === "ready") {
                Accessible.announce("Claude ACP adapter installed", Accessible.Polite);
            }
        }
    }

    // The answer of the person; the event of the runtime that follows changes
    // the section, and every panel and page that shows it.
    function setup(allow) {
        if (answering || Roost.commands === null) {
            return;
        }
        answering = true;
        setupError = "";
        Roost.commands.run(agent + ".chat.setup", {
            "allow": allow
        }, error => {
            // The backend sends no event when the runtime did not change (Failed again), so the reply frees the press.
            answering = false;
            if (error) {
                setupError = "Could not set up the chat: " + errorText(error);
                Accessible.announce(setupError, Accessible.Assertive);
            }
        });
    }

    function showDocument(document) {
        const settings = document && typeof document.settings === "object" && document.settings !== null ? document.settings : {};
        openSwitch.checked = settings.openInChat === true;
        expandSwitch.checked = settings.expandThoughts === true;
        statusLineSwitch.checked = settings.claudeStatusLine === true;
    }

    function write(key, value) {
        Roost.store.patch(pluginId, {
            "settings": {
                [key]: value
            }
        }, error => read());
    }

    function read() {
        Roost.store.get(pluginId, (error, result) => {
            if (!error) {
                showDocument(result.document);
            }
        });
    }

    Component.onCompleted: {
        read();
        if (Roost.bus !== null) {
            Roost.bus.subscribe(agent + ".chat.runtime", root, (name, payload) => root.applyRuntime(payload));
            // The read after adapterStarted and a runtime event are not ordered: an event that comes while the read is out wins (generation).
            Roost.bus.subscribe("session.adapterStarted", root, (name, payload) => {
                if (root.asked && (payload?.agents ?? []).indexOf(root.agent) >= 0) {
                    root.readRuntime();
                }
            });
        }
        Qt.callLater(shown);
    }

    ColumnLayout {
        id: column

        width: parent.width
        spacing: Roost.theme.space

        SettingsGroup {
            id: adapterSection

            objectName: "chatAdapterSection"
            visible: root.known
            title: "Adapter"

            SettingsRow {
                id: adapterRow

                title: "Claude ACP adapter"
                help: root.known ? root.adapterText(root.runtime) : ""
                helpName: "chatAdapterText"
                helpFont: Roost.theme.withWeight(Roost.theme.metaFont, Roost.theme.metaFont.weight, true)
                helpColor: root.runtimeState === "failed" ? Roost.theme.error : Roost.theme.textSecondary
                footer: Label {
                    objectName: "chatAdapterError"
                    Layout.fillWidth: true
                    visible: root.setupError !== ""
                    text: root.setupError
                    font: Roost.theme.metaFont
                    color: Roost.theme.error
                    wrapMode: Text.Wrap
                }

                // Download and Retry. While the download runs it stays, does
                // nothing and says so, and Cancel is another button beside it:
                // a double click or a double Enter on Download is not a Cancel.
                RoostButton {
                    id: adapterPrimary

                    objectName: "chatAdapterPrimary"
                    visible: root.runtimeState !== "ready"
                    variant: root.runtimeState !== "installing" ? "primary" : "normal"
                    text: root.runtimeState === "installing" ? "Downloading\u2026" : root.runtimeState === "failed" ? "Retry" : "Download"
                    onClicked: {
                        if (root.runtimeState !== "installing") {
                            root.setup(true);
                        }
                    }
                }

                RoostButton {
                    id: adapterCancel

                    objectName: "chatAdapterCancel"
                    visible: root.runtimeState === "installing"
                    text: "Cancel"
                    onClicked: root.setup(false)
                }

                RoostButton {
                    id: adapterDecline

                    objectName: "chatAdapterDecline"
                    visible: root.runtimeState === "consent"
                    text: "Don't Download"
                    onClicked: {
                        // The button goes with the answer: the keyboard goes to
                        // the switch, where a second Enter does nothing.
                        openSwitch.forceActiveFocus(Qt.TabFocusReason);
                        root.setup(false);
                    }
                }
            }
        }

        SettingsGroup {
            id: dialogsSection

            objectName: "chatDialogsSection"
            visible: root.dialogState !== "" || root.dialogError !== ""
            title: "Dialogs"

            SettingsRow {
                id: dialogRow

                title: "Answer dialogs in the chat"
                help: (root.dialogState === "installed" ? "Installed in Claude Code. " : root.dialogState === "stale" ? "Installed, but out of date or its helper is gone: reinstall. " : "Not installed. ") + "Permission requests, questions and plans show as cards in the chat; otherwise they are answered in the terminal. The plugin also adds a skill that lets Claude show files in the Files panel. Changes the Claude Code config for all sessions, not only roost's. Sessions that are already running need a restart to show their prompts in the chat."
                helpName: "chatDialogsText"
                footer: Label {
                    objectName: "chatDialogsError"
                    Layout.fillWidth: true
                    visible: root.dialogError !== ""
                    text: root.dialogError
                    font: Roost.theme.metaFont
                    color: Roost.theme.error
                    wrapMode: Text.Wrap
                }

                RoostButton {
                    objectName: "chatDialogsAction"
                    variant: root.dialogState === "installed" ? "normal" : "primary"
                    text: root.dialogBusy ? (root.dialogState === "installed" ? "Removing\u2026" : "Installing\u2026") : root.dialogState === "installed" ? "Remove" : root.dialogState === "stale" ? "Reinstall" : "Install"
                    onClicked: root.runDialogPlugin(root.dialogState === "installed" ? "remove" : "install")
                }

                // A plugin whose helper is gone can be taken away, not only
                // put back.
                RoostButton {
                    objectName: "chatDialogsRemove"
                    visible: root.dialogState === "stale"
                    text: "Remove"
                    onClicked: root.runDialogPlugin("remove")
                }
            }
        }

        SettingsGroup {
            id: limitsSection

            objectName: "chatLimitsSection"
            visible: root.limitsState !== "" || root.limitsError !== ""
            title: "Limits"

            SettingsRow {
                id: limitsRow

                title: "Show plan limits from Claude Code's status line"
                help: root.limitsState === "" ? "" : root.limitsHelp()
                helpName: "chatLimitsText"
                footer: Label {
                    objectName: "chatLimitsError"
                    Layout.fillWidth: true
                    visible: root.limitsError !== ""
                    text: root.limitsError
                    font: Roost.theme.metaFont
                    color: Roost.theme.error
                    wrapMode: Text.Wrap
                }

                RoostButton {
                    objectName: "chatLimitsAction"
                    // Nothing to change until the file reads: the button reads it again.
                    readonly property bool recheck: root.limitsState === "" || root.limitsBroken
                    variant: recheck || root.limitsState === "on" ? "normal" : "primary"
                    text: root.limitsBusy === "install" ? "Turning On\u2026" : root.limitsBusy === "remove" ? "Turning Off\u2026" : recheck ? "Check Again" : root.limitsState === "on" ? "Turn Off" : "Turn On"
                    onClicked: root.runLimitsRelay(recheck ? "status" : root.limitsState === "on" ? "remove" : "install")
                }
            }
        }

        SettingsGroup {
            id: sessionsSection

            title: "Sessions"

            SettingsRow {
                id: openRow

                title: "Open sessions in the chat"
                help: "Claude sessions open in the native chat instead of the terminal. Other agents, and terminals added with \"Split with…\", stay in the terminal."
                // Off is the default.
                modified: openSwitch.checked
                returnTo: openSwitch
                resetName: "openInChatReset"
                onReset: {
                    openSwitch.checked = false;
                    root.write("openInChat", false);
                }

                RoostSwitch {
                    id: openSwitch

                    objectName: "openInChatSwitch"
                    Accessible.name: openRow.title
                    onToggled: root.write("openInChat", checked)
                }
            }

            SettingsRow {
                id: expandRow

                title: "Always expand thoughts"
                help: "Thoughts in the chat show their whole text without a click."
                // Off is the default.
                modified: expandSwitch.checked
                returnTo: expandSwitch
                resetName: "expandThoughtsReset"
                onReset: {
                    expandSwitch.checked = false;
                    root.write("expandThoughts", false);
                }

                RoostSwitch {
                    id: expandSwitch

                    objectName: "expandThoughtsSwitch"
                    Accessible.name: expandRow.title
                    onToggled: root.write("expandThoughts", checked)
                }
            }

            SettingsRow {
                id: statusLineRow

                title: "Show Claude Code's status line"
                help: "The output of your statusLine command under the chat. Off: the command is not run for chats."
                // Off is the default.
                modified: statusLineSwitch.checked
                returnTo: statusLineSwitch
                resetName: "claudeStatusLineReset"
                onReset: {
                    statusLineSwitch.checked = false;
                    root.write("claudeStatusLine", false);
                }

                RoostSwitch {
                    id: statusLineSwitch

                    objectName: "claudeStatusLineSwitch"
                    Accessible.name: statusLineRow.title
                    onToggled: root.write("claudeStatusLine", checked)
                }
            }
        }
    }

    Connections {
        target: Roost

        function onConnectedChanged() {
            if (Roost.connected && root.asked) {
                root.readRuntime();
                root.runDialogPlugin("status");
                root.runLimitsRelay("status");
            }
        }
    }

    Connections {
        target: root.Window.window

        function onActiveFocusItemChanged() {
            if (root.Window.active) {
                root.lastKeyboard = root.Window.window.activeFocusItem;
            }
        }
    }

    Connections {
        target: Roost.store

        function onChanged(plugin, document) {
            if (plugin === root.pluginId) {
                root.showDocument(document);
            }
        }
    }
}
