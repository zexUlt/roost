import QtQuick
import Roost.Api

// The panel terminal.shell: a plain shell in a slot of the layout (design.md
// §6, "Оболочка в раскладке"). "Split with… Shell" makes it with the directory
// of the session of the panel it was split from in `panelState.cwd`; the
// layout keeps that directory and nothing else. The panel runs its own login
// shell with `shell.spawn` in it as soon as roostd is connected: a window that
// is restarted, or a roostd that is, starts a new shell in the same
// directory. Closing the panel kills the shell. The exit line and Kill are the
// ShellView of Roost.Api, as in the shell area of the window; the title, the
// directory and Kill are in the header of the layout (PanelHeader.qml).
FocusScope {
    id: root

    // The state that the layout keeps for this panel (the shell writes it
    // before the panel starts): `cwd`, the directory of the shell; none or ""
    // is $HOME.
    property var panelState: ({})

    readonly property real minimumWidth: 200
    readonly property real minimumHeight: 3 * view.lineHeight + 1

    // The header of the layout shows these.
    readonly property string panelTitle: view.terminal.title !== "" ? view.terminal.title : "Shell"
    readonly property string panelSubtitle: view.directory !== "" ? view.directory : "~"
    readonly property Item panelControls: view.headControls

    readonly property string cwd: panelState !== null && typeof panelState.cwd === "string" ? panelState.cwd : ""
    // A shell is to be started: nothing runs, and nothing waits for Enter.
    readonly property bool needsShell: Roost.connected && view.shellId === "" && !view.dead && !view.busy

    // Not inside the change: the start sets `busy`, which `needsShell` reads.
    function startIfNeeded() {
        if (needsShell) {
            view.start();
        }
    }

    onNeedsShellChanged: Qt.callLater(startIfNeeded)

    // Set by the loader before it takes the panel down, while the owner of its
    // calls is alive (Roost.call from Component.onDestruction has no owner
    // left): the shell goes with the panel.
    property bool unloading: false
    onUnloadingChanged: if (unloading) {
        view.active = false;
        view.release();
    }

    // A hidden panel (another tab) has no session, so its item never says
    // "disconnected": the shell of the old roostd is forgotten here, and a new
    // one starts in the same directory when roostd is back.
    Connections {
        target: Roost

        function onConnectedChanged() {
            if (!Roost.connected) {
                view.reset();
            }
        }
    }

    Component.onCompleted: {
        // After the window has written `panelState`, which comes once the panel
        // is made.
        Qt.callLater(startIfNeeded);
        if (Roost.commands !== null) {
            // The item copies and pastes on the same keys by itself; with the
            // table's key (terminal.shell in `when`) the panel with the
            // keyboard runs the command and the others decline.
            Roost.commands.registerCommand("terminal.copy", () => view.terminal.activeFocus ? view.terminal.copy() : Roost.commands.decline);
            Roost.commands.registerCommand("terminal.paste", () => view.terminal.activeFocus ? view.terminal.pasteClipboard() : Roost.commands.decline);
        }
    }

    ShellView {
        id: view

        anchors.fill: parent
        focus: true
        keepEnded: true
        padded: true
        headShown: false
        startDirectory: () => root.cwd
    }
}
