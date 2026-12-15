import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Roost.Api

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
// Below, one switch, off by default, that picks what a session opens in, the
// agent's own TUI or the panel chat.view. The window reads the value and swaps
// the view of the terminal slot of the default layout (roost/shell.cpp).
//
// The page reads and writes the document of its plugin: `settings.openInChat`
// is the user's, written here with one store.patch. The page follows
// store.changed.
Item {
    id: root

    // Set by the window before Component.onCompleted.
    property string pluginId

    implicitHeight: column.implicitHeight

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

    function percent(runtime) {
        const whole = runtime.downloadBytes;
        const got = runtime.receivedBytes;
        return typeof whole === "number" && whole > 0 && typeof got === "number" ? " " + Math.max(0, Math.min(100, Math.floor(got * 100 / whole))) + "%" : "";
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
            return "Downloading Claude ACP adapter" + version(runtime) + "…" + percent(runtime);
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

    // On a window, and shown: an item with no parent counts as visible, and the
    // window puts the page in its place only after it is made.
    readonly property bool onScreen: visible && Window.window !== null

    // The first show reads; the later ones keep what the events brought.
    function shown() {
        if (!asked && onScreen) {
            asked = true;
            readRuntime();
        }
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
        spacing: 8

        ColumnLayout {
            id: adapterSection

            objectName: "chatAdapterSection"
            Layout.fillWidth: true
            Layout.bottomMargin: 8
            visible: root.known
            spacing: 8

            Label {
                text: "Claude ACP adapter"
                font: Roost.theme.uiFont
                color: Roost.theme.text
            }

            Label {
                objectName: "chatAdapterText"
                Layout.fillWidth: true
                text: root.known ? root.adapterText(root.runtime) : ""
                font: Roost.theme.withWeight(Roost.theme.metaFont, Roost.theme.metaFont.weight, true)
                color: root.runtimeState === "failed" ? Roost.theme.error : Roost.theme.textSecondary
                wrapMode: Text.Wrap
            }

            RowLayout {
                spacing: 8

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

            Label {
                objectName: "chatAdapterError"
                Layout.fillWidth: true
                visible: root.setupError !== ""
                text: root.setupError
                font: Roost.theme.metaFont
                color: Roost.theme.error
                wrapMode: Text.Wrap
            }
        }

        Switch {
            id: openSwitch

            objectName: "openInChatSwitch"
            implicitHeight: 38
            font: Roost.theme.uiFont
            spacing: 12
            text: "Open sessions in the chat"
            onToggled: Roost.store.patch(root.pluginId, {
                "settings": {
                    "openInChat": checked
                }
            }, error => root.read())

            // The track and the knob in the tokens: `primary` on, `textMuted`
            // off (the knob keeps its contrast).
            indicator: Rectangle {
                x: openSwitch.leftPadding
                y: (openSwitch.height - height) / 2
                implicitWidth: 40
                implicitHeight: 22
                radius: height / 2
                color: openSwitch.checked ? Roost.theme.primary : Roost.theme.textMuted

                // The ring of the focus around the track, outside with a gap
                // of 2 px.
                Rectangle {
                    anchors.fill: parent
                    anchors.margins: -(2 + Roost.theme.cursorRingWidth)
                    visible: openSwitch.visualFocus
                    radius: height / 2
                    color: "transparent"
                    border.width: Roost.theme.cursorRingWidth
                    border.color: Roost.theme.focus
                }

                Rectangle {
                    x: openSwitch.checked ? parent.width - width - 2 : 2
                    y: 2
                    width: parent.height - 4
                    height: width
                    radius: width / 2
                    color: Roost.theme.surface
                }
            }
            contentItem: Text {
                text: openSwitch.text
                font: openSwitch.font
                color: Roost.theme.text
                verticalAlignment: Text.AlignVCenter
                leftPadding: openSwitch.indicator.width + openSwitch.spacing
            }
            background: null
        }

        Label {
            Layout.fillWidth: true
            text: "Claude sessions open in the native chat instead of the terminal. Other agents, and terminals added with \"Split with…\", stay in the terminal."
            font: Roost.theme.metaFont
            color: Roost.theme.textSecondary
            wrapMode: Text.Wrap
        }
    }

    Connections {
        target: Roost

        function onConnectedChanged() {
            if (Roost.connected && root.asked) {
                root.readRuntime();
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
