import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Roost.Api

// The shell area (design.md §6, "Область оболочки"): one shell of the window
// in a strip at the bottom of the work area, as the panel of VS Code under its
// editor. It is not a panel of the layout and not a bottom panel of a plugin:
// the layout only leaves room for it (`LayoutView.bottomReserve`). The shell is
// a login shell that roostd spawns (`shell.spawn`) at the first opening, in
// the directory that `startDirectory()` gives; it belongs to the connection of
// the window, so it goes with it and a new window starts the area closed.
//
// The head is one line, `<title> — <cwd>`, the title the program set and the
// directory its shell told (OSC 7), and two buttons: Hide (the shell keeps
// running) and Kill (asks first while a program runs). The shell that exits
// with 0 or is killed is gone and the area closes; one that exits with another
// code stays, dimmed, with a bar at the bottom that says the code and that
// Enter starts a new shell. `unseen` is set when output comes while the area is
// closed.
//
// A closed area is not hidden: its height is zero and it clips, but the item
// of the terminal is still shown (a hidden one gives its session up and would
// miss the output); it keeps its size, so the shell is not resized by it.
//
// The keyboard in the terminal has the panel type `terminal.shell` for the
// keymap (the area is a `shellPanel` for KeyMatcher).
Item {
    id: area

    // The command of the shell as a list; null is the login shell of roostd.
    // Tests set it, so that no shell of the user is run.
    property var command: null
    // A function that gives the directory for a new shell: "" for $HOME.
    property var startDirectory: () => ""
    // The strip is shown.
    property bool open: false
    // The id of the shell that roostd runs, "" if there is none.
    property string shellId: ""
    // The shell has ended and stays on screen (a code other than 0), or could
    // not be started; `deadText` is the line of the bar.
    property string deadText: ""
    // The shell wrote output while the area was closed.
    property bool unseen: false
    // The directory the shell was started in, and the one of the last start.
    property string startedIn: ""
    // A start or a kill is on its way.
    property bool busy: false
    property bool killing: false

    // The keyboard is in the area: its ring is drawn, and the ring of the
    // card of the layout is not (LayoutView.bottomFocused). Held as in
    // BottomPanelArea: a popup or an inactive window takes the keyboard away
    // without moving it, so only a panel of the layout or the bottom area
    // clears it.
    property bool focused: false

    readonly property bool running: shellId !== "" && deadText === ""
    readonly property bool dead: deadText !== ""
    readonly property alias terminal: terminal
    readonly property string directory: terminal.workingDirectory !== "" ? terminal.workingDirectory : startedIn
    // Without OSC 7 the directory is the one the shell started in ("" is
    // $HOME, shown as "~"); shell integration (#385) will tell the real one.
    readonly property string headText: (terminal.title !== "" ? terminal.title : "Shell") + " — " + (directory !== "" ? directory : "~")

    readonly property int verticalPadding: 4
    readonly property int horizontalPadding: 8
    readonly property real lineHeight: probe.implicitHeight
    readonly property real headerHeight: lineHeight + 2 * verticalPadding
    // The height of the strip when it is open: about ten lines, and not more
    // than half of what the window has.
    readonly property real fullHeight: Math.min(1 + headerHeight + 10 * lineHeight, parent ? parent.height / 2 : 0)
    // The room the layout leaves for it.
    readonly property real reserve: open ? fullHeight : 0

    // The strip went out of sight: the window takes the keyboard back if it
    // was here.
    signal hidden

    function toggle() {
        if (open) {
            hide();
        } else {
            show();
        }
    }

    function show() {
        open = true;
        unseen = false;
        if (shellId === "" && !busy) {
            start();
        }
        Qt.callLater(() => terminal.forceActiveFocus());
    }

    function hide() {
        open = false;
        hidden();
    }

    // The shell is gone: nothing is kept, the area closes.
    function reset() {
        shellId = "";
        deadText = "";
        unseen = false;
        killing = false;
        open = false;
        hidden();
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
            // The area was closed or killed while the spawn was on its way:
            // nobody is going to see this shell.
            if (!error && !open) {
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
        if (killing || (found !== null && Number(found[1]) === 0)) {
            reset();
        } else if (shellId !== "") {
            const what = found !== null ? "exited with code " + found[1] : terminal.statusMessage.startsWith("was ") ? terminal.statusMessage : "ended: " + terminal.statusMessage;
            deadText = "The shell " + what + ". Press Enter to start a new shell.";
            Accessible.announce(deadText, Accessible.Assertive);
        }
    }

    function kill() {
        if (dead || shellId === "") {
            reset();
            return;
        }
        killing = true;
        Roost.call("shell.kill", {
            "id": shellId
        }, error => {
            // Gone already: nothing is left to wait for.
            if (error) {
                reset();
            }
        });
    }

    function askKill() {
        keyboardBeforeKill = terminal.activeFocus;
        if (running) {
            killDialog.open();
        } else {
            kill();
        }
    }

    property bool keyboardBeforeKill: false

    // Enter on a shell that has ended starts a new one.
    function restart() {
        shellId = "";
        start();
    }

    visible: parent !== null
    clip: true
    anchors.left: parent ? parent.left : undefined
    anchors.right: parent ? parent.right : undefined
    anchors.bottom: parent ? parent.bottom : undefined
    height: reserve

    onOpenChanged: {
        if (!open) {
            focused = false;
        }
    }

    // The header is no divider: a drag on it does not reach the split of the
    // list and the terminals under the area.
    MouseArea {
        anchors.fill: parent
    }

    Connections {
        target: area.Window.window

        function onActiveFocusItemChanged() {
            for (let item = area.Window.activeFocusItem; item !== null; item = item.parent) {
                if (item === area) {
                    area.focused = area.open;
                    return;
                }
                if (item.objectName === "panelSlot" || item.objectName === "bottomPanelArea") {
                    area.focused = false;
                    return;
                }
            }
        }
    }

    Label {
        id: probe

        visible: false
        text: "Ag"
    }

    Rectangle {
        anchors.fill: parent
        color: Roost.theme.surface
    }

    Rectangle {
        objectName: "shellAreaLine"
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        height: 1
        color: Roost.theme.line
    }

    // The strip as a place of the keymap: a `terminal.shell` panel.
    FocusScope {
        id: scope

        objectName: "shellPanel"
        property string panelType: "terminal.shell"

        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        height: area.fullHeight

        RowLayout {
            id: head

            objectName: "shellHead"
            visible: area.open
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.top: parent.top
            anchors.topMargin: 1
            anchors.leftMargin: area.horizontalPadding
            anchors.rightMargin: area.horizontalPadding
            height: area.headerHeight
            spacing: 4

            Label {
                objectName: "shellHeadText"
                Layout.fillWidth: true
                textFormat: Text.PlainText
                text: area.headText
                color: area.dead ? Roost.theme.textMuted : Roost.theme.textSecondary
                font: Roost.theme.withWeight(Roost.theme.rowFont, Font.DemiBold)
                elide: Text.ElideMiddle
            }

            HeadButton {
                objectName: "shellHide"
                accessibleName: "Hide the shell"
                // Tabler Icons, icons/outline/chevron-down.svg.
                paths: '<path d="M6 9l6 6l6 -6"/>'
                onClicked: area.hide()
            }

            HeadButton {
                objectName: "shellKill"
                accessibleName: "Kill the shell"
                // Tabler Icons, icons/outline/trash.svg.
                paths: '<path d="M4 7l16 0"/><path d="M10 11l0 6"/><path d="M14 11l0 6"/><path d="M5 7l1 12a2 2 0 0 0 2 2h8a2 2 0 0 0 2 -2l1 -12"/><path d="M9 7v-3a1 1 0 0 1 1 -1h6a1 1 0 0 1 1 1v3"/>'
                onClicked: area.askKill()
            }
        }

        TerminalItem {
            id: terminal

            objectName: "shellTerminal"
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.top: head.bottom
            anchors.leftMargin: Roost.theme.cornerInset
            anchors.rightMargin: Roost.theme.cornerInset
            height: Math.max(0, area.fullHeight - 1 - area.headerHeight - (area.dead ? deadBar.height : 0))
            focus: true
            font: Roost.theme.terminalFont
            session: area.shellId !== "" ? ({
                    "agent": "shell",
                    "id": area.shellId
                }) : null

            onStatusChanged: {
                if (status === "ended" || status === "failed") {
                    area.ended();
                } else if (status === "disconnected") {
                    // roostd is gone, and its shells with it.
                    area.reset();
                }
            }
            onOutput: {
                if (!area.open && area.running) {
                    area.unseen = true;
                }
            }

            function handleEnter(event) {
                if (area.dead && !area.busy) {
                    area.restart();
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
            visible: area.dead && area.open
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.bottom: parent.bottom
            height: area.lineHeight + 2 * area.verticalPadding
            color: Roost.theme.problemsBackground

            Label {
                objectName: "shellDeadText"
                anchors.fill: parent
                anchors.leftMargin: area.horizontalPadding
                anchors.rightMargin: area.horizontalPadding
                verticalAlignment: Text.AlignVCenter
                textFormat: Text.PlainText
                elide: Text.ElideRight
                text: area.deadText
                color: Roost.theme.problemsText
            }
        }
    }

    // Inside the strip, over its edge, as the ring of the bottom area.
    PanelRing {
        objectName: "shellPanelRing"
        frameRadius: 0
        inside: true
        visible: area.focused
    }

    // A quiet icon button of the head: no focus (a click leaves the keyboard
    // where it is), `hoverBackground` under the mouse, a picture of strokes
    // (Tabler Icons, THIRD_PARTY_LICENSES) as StatusBar.qml makes it.
    component HeadButton: Button {
        id: control

        property string paths: ""
        property string accessibleName: ""
        readonly property color tint: hovered ? Roost.theme.text : Roost.theme.textSecondary
        readonly property string svg: '<svg xmlns="http://www.w3.org/2000/svg" width="24" height="24" viewBox="0 0 24 24" fill="none" stroke="rgb(' + Math.round(tint.r * 255) + "," + Math.round(tint.g * 255) + "," + Math.round(tint.b * 255) + ')" stroke-width="2" stroke-linecap="round" stroke-linejoin="round">' + paths + "</svg>"

        Layout.preferredHeight: area.headerHeight
        implicitWidth: area.headerHeight + 8
        focusPolicy: Qt.NoFocus
        Accessible.name: accessibleName

        contentItem: Item {
            Image {
                anchors.centerIn: parent
                width: 16
                height: 16
                source: "data:image/svg+xml;utf8," + encodeURIComponent(control.svg)
                sourceSize: Qt.size(16 * Screen.devicePixelRatio, 16 * Screen.devicePixelRatio)
                fillMode: Image.PreserveAspectFit
            }
        }

        background: Rectangle {
            radius: Roost.theme.radiusControl
            color: control.down ? Roost.theme.pressedBackground : control.hovered ? Roost.theme.hoverBackground : "transparent"
        }
    }

    ConfirmDialog {
        id: killDialog

        objectName: "shellKillDialog"
        title: "Kill the shell?"
        text: "The running program ends."
        confirmText: "Kill"
        destructive: true
        onConfirmed: area.kill()
        // The keyboard goes back to the shell if it was there, else it stays
        // where it was.
        onClosed: if (area.open && area.keyboardBeforeKill) {
            terminal.forceActiveFocus();
        }
    }
}
