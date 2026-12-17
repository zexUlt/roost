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
// The shell, its head, its exit line and the Kill question are the ShellView of
// Roost.Api, which the panel `terminal.shell` of the plugin terminal shows too;
// the area adds the strip: opening, the height, `unseen`, the ring.
//
// The keyboard in the terminal has the panel type `terminal.shell` for the
// keymap (the area is a `shellPanel` for KeyMatcher).
Item {
    id: area

    // The command of the shell as a list; null is the login shell of roostd.
    // Tests set it, so that no shell of the user is run.
    property alias command: view.command
    // A function that gives the directory for a new shell: "" for $HOME.
    property alias startDirectory: view.startDirectory
    // The strip is shown.
    property bool open: false
    // The id of the shell that roostd runs, "" if there is none.
    property alias shellId: view.shellId
    // The shell has ended and stays on screen (a code other than 0), or could
    // not be started; `deadText` is the line of the bar.
    property alias deadText: view.deadText
    // The shell wrote output while the area was closed.
    property bool unseen: false
    // The key of terminal.toggleShell, for the tooltip of the hide button.
    property alias toggleKey: view.hideKey
    // The directory the shell was started in, and the one of the last start.
    property alias startedIn: view.startedIn
    // A start or a kill is on its way.
    property alias busy: view.busy
    property alias killing: view.killing

    // The keyboard is in the area: its ring is drawn, and the ring of the
    // card of the layout is not (LayoutView.bottomFocused). Held as in
    // BottomPanelArea: a popup or an inactive window takes the keyboard away
    // without moving it, so only a panel of the layout or the bottom area
    // clears it.
    property bool focused: false

    readonly property alias running: view.running
    readonly property alias dead: view.dead
    readonly property alias terminal: view.terminal
    readonly property alias directory: view.directory
    readonly property alias headText: view.headText

    readonly property alias verticalPadding: view.verticalPadding
    readonly property alias horizontalPadding: view.horizontalPadding
    readonly property alias lineHeight: view.lineHeight
    readonly property alias headerHeight: view.headerHeight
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

    function start() {
        view.start();
    }

    function kill() {
        view.kill();
    }

    function askKill() {
        view.askKill();
    }

    // Enter on a shell that has ended starts a new one.
    function restart() {
        view.restart();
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

        ShellView {
            id: view

            anchors.fill: parent
            focus: true
            active: area.open
            shown: area.open
            hideVisible: true
            // The shell is gone (a clean end, a kill, a lost roostd): the area
            // closes.
            onGone: {
                area.unseen = false;
                area.open = false;
                area.hidden();
            }
            onHideRequested: area.hide()
        }

        Connections {
            target: view.terminal

            function onOutput() {
                if (!area.open && area.running) {
                    area.unseen = true;
                }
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
}
