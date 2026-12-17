import QtQuick
import Roost.Api

// The question before "Restart roostd": the restart closes the terminals and
// agents that run in roostd. Both buttons that restart it (the banner of a
// refused connection in Main.qml, the callout of the Plugins page in
// SettingsWindow.qml) ask it, each with its own instance: the settings window
// is a window of its own and a dialog opens in the window of its parent.
// The button calls `ask(button)`. On close the keyboard goes back to where it
// was before the question (design.md §19), or, when that item is gone, hidden or
// disabled (the button itself, once the restart has been answered yes: the
// banner and the callout go away), to the window.
ConfirmDialog {
    id: root

    // The restart is still wanted: the condition that shows the button. The
    // owner binds it. Without it the question is not asked and a yes sends
    // nothing.
    property bool needed: false

    // The user answered yes and the restart is still wanted.
    signal restartConfirmed
    // The keyboard went to the window, not to an item the user had: the
    // layout of the main window takes it to a panel.
    signal keyboardLost

    // The item that had the keyboard when the question was asked, and the
    // button that asked it.
    property Item previous: null
    property Item opener: null
    property bool answeredYes: false

    // Asked by `button`; the keyboard of its window is remembered.
    function ask(button) {
        if (!root.needed || root.opened) {
            return;
        }
        root.opener = button;
        root.previous = root.parent.Window.activeFocusItem;
        root.answeredYes = false;
        root.open();
    }

    function usable(item) {
        return item !== null && item.visible && item.enabled;
    }

    // Not "confirmDialog": the layout asks with that one, the tests tell them apart.
    objectName: "restartDialog"
    title: "Restart roostd?"
    text: "The terminals and agents that run in roostd (shells, Codex) are closed. Claude sessions keep running and the window reconnects to them."
    confirmText: "Restart"
    onConfirmed: {
        root.answeredYes = true;
        if (root.needed) {
            root.restartConfirmed();
        }
    }
    onNeededChanged: {
        if (!root.needed && root.opened) {
            root.close();
        }
    }
    onClosed: {
        const target = root.previous;
        const goesAway = root.answeredYes && target === root.opener;
        root.previous = null;
        root.answeredYes = false;
        if (!goesAway && root.usable(target)) {
            target.forceActiveFocus(Qt.TabFocusReason);
            return;
        }
        // The popup gave the keyboard back to the item it took it from, which
        // may be the button that goes away: let it go, the window takes it.
        const held = root.parent.Window.activeFocusItem;
        if (held !== null && (goesAway || !root.usable(held))) {
            held.focus = false;
        }
        root.parent.Window.contentItem.forceActiveFocus(Qt.TabFocusReason);
        root.keyboardLost();
    }
}
