import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Roost.Api

// One shell of the window with its head, its terminal and its exit line
// (design.md §6): the part that the shell area of the window (ShellArea.qml)
// and the panel `terminal.shell` of the plugin terminal have in common. The
// shell is a login shell that roostd spawns (`shell.spawn`) when the host calls
// `start()`, in the directory that `startDirectory()` gives; it belongs to the
// connection of the window, so it goes with it.
//
// The head is one line, `<title> — <cwd>`, the title the program set and the
// directory its shell told (OSC 7), and the buttons: Hide (when `hideVisible`)
// and Kill (asks first while a program runs). A shell that exits with another
// code stays, with a bar at the bottom that says the code and that Enter
// starts a new shell. The host decides what a clean end does: with `keepEnded`
// that end stays on screen as well, else the view says `gone()` and the host
// closes. The host calls `start()` and `show`s or hides the view; it also
// closes a shell that is not wanted any more (`kill()`).
FocusScope {
    id: view

    // The command of the shell as a list; null is the login shell of roostd.
    // Tests set it, so that no shell of the user is run.
    property var command: null
    // A function that gives the directory for a new shell: "" for $HOME.
    property var startDirectory: () => ""
    // A shell is wanted: a spawn that comes back when it is false is killed.
    property bool active: true
    // The head and the exit line are shown.
    property bool shown: true
    // Any end of the shell stays on screen with the exit line; else an end with
    // code 0 and a kill make `gone()`.
    property bool keepEnded: false
    // The Hide button of the head and the key of its tooltip.
    property bool hideVisible: false
    property string hideKey: ""
    // The id of the shell that roostd runs, "" if there is none.
    property string shellId: ""
    // The shell has ended and stays on screen (a code other than 0), or could
    // not be started; `deadText` is the line of the bar.
    property string deadText: ""
    // The directory the shell was started in, and the one of the last start.
    property string startedIn: ""
    // A start or a kill is on its way.
    property bool busy: false
    property bool killing: false
    // The keyboard was on the terminal when Kill was asked.
    property bool keyboardBeforeKill: false
    // The cells keep the inset of the terminal panel (20 px left, the card's
    // `cornerInset` right and bottom); else only `cornerInset` at the sides.
    property bool padded: false
    // The head is drawn here; false where the host shows the title, the
    // directory and the buttons in its own header (the panel of the layout:
    // `headControls` is its `panelControls`).
    property bool headShown: true

    readonly property bool running: shellId !== "" && deadText === ""
    readonly property bool dead: deadText !== ""
    readonly property alias terminal: terminal
    readonly property string directory: terminal.workingDirectory !== "" ? terminal.workingDirectory : startedIn
    // Without OSC 7 the directory is the one the shell started in ("" is
    // $HOME, shown as "~"); shell integration (#385) will tell the real one.
    readonly property string headText: (terminal.title !== "" ? terminal.title : "Shell") + " — " + (directory !== "" ? directory : "~")

    readonly property int verticalPadding: Roost.theme.spaceSmall
    readonly property int horizontalPadding: Roost.theme.space
    readonly property real lineHeight: probe.implicitHeight
    readonly property real headerHeight: lineHeight + 2 * verticalPadding
    // What the head takes of the view.
    readonly property real headTake: headShown ? 1 + headerHeight : 0
    // Hide and Kill, in the head or in the header of the host.
    readonly property alias headControls: controlsRow

    // The shell is gone and nothing of it stays: the host closes.
    signal gone
    // The Hide button was pressed.
    signal hideRequested

    // The shell is gone: nothing is kept.
    function reset() {
        shellId = "";
        deadText = "";
        killing = false;
        gone();
    }

    function start() {
        // A shell that ended is started again where it was, $HOME included.
        const directory = dead ? startedIn : startDirectory();
        const params = {};
        if (directory !== "") {
            params.cwd = directory;
        }
        if (command !== null) {
            params.command = command;
        }
        busy = true;
        deadText = "";
        startedIn = directory;
        Roost.call("shell.spawn", params, (error, result) => {
            busy = false;
            // Only a host that stays (the shell area) gets this answer after
            // it stopped wanting the shell. The answer of a closed panel is
            // dropped with its call owner, so that shell lives until the
            // connection of the window closes (06-panels.md, the known limit).
            if (!error && !active) {
                Roost.call("shell.kill", {
                    "id": result.id
                }, () => {});
                return;
            }
            if (error) {
                deadText = "Could not start the shell: " + (error.message ?? error) + ". Press Enter to try again.";
                Accessible.announce(deadText, Accessible.Assertive);
                return;
            }
            shellId = result.id;
        });
    }

    // The end of the shell, from the status of the item: the code is in the
    // message ("exited with code N").
    function ended() {
        const found = /exited with code (\d+)/.exec(terminal.statusMessage);
        if (!keepEnded && (killing || (found !== null && Number(found[1]) === 0))) {
            reset();
        } else if (shellId !== "") {
            const what = found !== null ? "exited with code " + found[1] : killing ? "was killed" : terminal.statusMessage.startsWith("was ") ? terminal.statusMessage : "ended: " + terminal.statusMessage;
            killing = false;
            deadText = "The shell " + what + ". Press Enter to start a new shell.";
            Accessible.announce(deadText, Accessible.Assertive);
        }
    }

    function kill() {
        if (dead || shellId === "") {
            // A host that keeps the end has nothing to close.
            if (!keepEnded) {
                reset();
            }
            return;
        }
        killing = true;
        Roost.call("shell.kill", {
            "id": shellId
        }, error => {
            // Gone already: nothing is left to wait for (its end comes as
            // the status of the item when the host keeps it).
            if (error && !keepEnded) {
                reset();
            } else if (error) {
                killing = false;
            }
        });
    }

    // The shell is not wanted any more and the view is going: the shell of
    // roostd ends with it (a shell that is already dead has nothing to end).
    function release() {
        if (shellId !== "" && !dead) {
            Roost.call("shell.kill", {
                "id": shellId
            }, () => {});
        }
    }

    function askKill() {
        keyboardBeforeKill = terminal.activeFocus;
        if (running) {
            killDialog.open();
        } else {
            kill();
        }
    }

    // Enter on a shell that has ended starts a new one.
    function restart() {
        shellId = "";
        start();
    }

    Label {
        id: probe

        visible: false
        text: "Ag"
    }

    RowLayout {
        id: head

        objectName: "shellHead"
        visible: view.shown && view.headShown
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        anchors.topMargin: view.headShown ? 1 : 0
        anchors.leftMargin: view.horizontalPadding
        anchors.rightMargin: view.horizontalPadding
        height: view.headShown ? view.headerHeight : 0
        spacing: Roost.theme.spaceSmall

        Label {
            objectName: "shellHeadText"
            Layout.fillWidth: true
            textFormat: Text.PlainText
            text: view.headText
            color: view.dead ? Roost.theme.textMuted : Roost.theme.textSecondary
            font: Roost.theme.withWeight(Roost.theme.rowFont, Font.DemiBold)
            elide: Text.ElideMiddle
        }

        Row {
            id: controlsRow

            objectName: "shellControls"
            Layout.preferredHeight: view.headerHeight
            spacing: Roost.theme.spaceSmall

            RoostIconButton {
                objectName: "shellHide"
                visible: view.hideVisible
                implicitHeight: view.headShown ? view.headerHeight : Roost.theme.iconButtonSize
                implicitWidth: view.headShown ? view.headerHeight + 8 : Roost.theme.iconButtonSize
                focusPolicy: Qt.NoFocus
                tip: "Hide the shell"
                key: view.hideKey
                // Tabler Icons, icons/outline/chevron-down.svg.
                paths: '<path d="M6 9l6 6l6 -6"/>'
                onClicked: view.hideRequested()
            }

            RoostIconButton {
                objectName: "shellKill"
                // Nothing is left to kill on the exit line of a shell that stays.
                enabled: !(view.dead && view.keepEnded)
                implicitHeight: view.headShown ? view.headerHeight : Roost.theme.iconButtonSize
                implicitWidth: view.headShown ? view.headerHeight + 8 : Roost.theme.iconButtonSize
                focusPolicy: Qt.NoFocus
                tip: "Kill the shell"
                // Tabler Icons, icons/outline/trash.svg.
                paths: '<path d="M4 7l16 0"/><path d="M10 11l0 6"/><path d="M14 11l0 6"/><path d="M5 7l1 12a2 2 0 0 0 2 2h8a2 2 0 0 0 2 -2l1 -12"/><path d="M9 7v-3a1 1 0 0 1 1 -1h6a1 1 0 0 1 1 1v3"/>'
                onClicked: view.askKill()
            }
        }
    }

    TerminalItem {
        id: terminal

        objectName: "shellTerminal"
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: head.bottom
        anchors.leftMargin: view.padded ? 20 : Roost.theme.cornerInset
        anchors.rightMargin: Roost.theme.cornerInset
        height: Math.max(0, view.height - view.headTake - (view.dead ? deadBar.height : 0) - (view.padded ? Roost.theme.cornerInset : 0))
        focus: true
        font: Roost.theme.terminalFont
        session: view.shellId !== "" ? ({
                "agent": "shell",
                "id": view.shellId
            }) : null

        onStatusChanged: {
            if (status === "ended" || status === "failed") {
                view.ended();
            } else if (status === "disconnected") {
                // roostd is gone, and its shells with it.
                view.reset();
            }
        }

        function handleEnter(event) {
            if (view.dead && !view.busy) {
                view.restart();
            } else {
                event.accepted = false;
            }
        }

        Keys.onReturnPressed: event => handleEnter(event)
        Keys.onEnterPressed: event => handleEnter(event)
    }

    Rectangle {
        id: deadBar

        objectName: "shellDeadBar"
        visible: view.dead && view.shown
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        height: Math.max(view.lineHeight, deadLabel.implicitHeight) + 2 * view.verticalPadding
        color: Roost.theme.problemsBackground

        Label {
            id: deadLabel

            objectName: "shellDeadText"
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.verticalCenter: parent.verticalCenter
            anchors.leftMargin: view.horizontalPadding
            anchors.rightMargin: view.horizontalPadding
            textFormat: Text.PlainText
            // A narrow panel wraps the line, so that the action is read.
            wrapMode: Text.WordWrap
            text: view.deadText
            color: Roost.theme.problemsText
        }
    }

    ConfirmDialog {
        id: killDialog

        objectName: "shellKillDialog"
        title: "Kill the shell?"
        text: "The running program ends."
        confirmText: "Kill"
        destructive: true
        onConfirmed: view.kill()
        // The keyboard goes back to the shell if it was there, else it stays
        // where it was.
        onClosed: if (view.active && view.keyboardBeforeKill) {
            terminal.forceActiveFocus();
        }
    }
}
