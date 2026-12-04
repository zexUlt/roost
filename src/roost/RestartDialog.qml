import QtQuick

// The question before "Restart roostd": the restart closes the terminals and
// agents that run in roostd. Both buttons that restart it (the banner of a
// refused connection in Main.qml, the callout of the Plugins page in
// SettingsWindow.qml) ask it, each with its own instance: the settings window
// is a window of its own and a dialog opens in the window of its parent.
// `opener` is the button that opened it: the keyboard goes back to it on close.
ConfirmDialog {
    // The button that opened the dialog, or null.
    property Item opener: null

    // Not "confirmDialog": the layout asks with that one, the tests tell them apart.
    objectName: "restartDialog"
    title: "Restart roostd?"
    text: "The terminals and agents that run in roostd (shells, Codex, Gemini) are closed. Claude sessions keep running and the window reconnects to them."
    confirmText: "Restart"
    onClosed: {
        if (opener !== null) {
            opener.forceActiveFocus(Qt.TabFocusReason);
        }
    }
}
