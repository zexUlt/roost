import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Roost.Api

// The capture of a key for a command (design.md §16, "Запись из окна"): the
// user presses the combination, and the dialog says it by `captured`; the
// window decides what follows. Escape and Cancel decline. While `conflict`
// is set the dialog does not capture: it shows the warning with "Move key" and
// Cancel, and `confirmed` is "Move key" (the dialog stays until the window
// closes it). The look is the one of the other dialogs
// (a card, the accepting button primary), see design.md §18.
//
// A dialog, not a mode of the row: a key that is caught by the window's table
// does not reach a field of the window, but the matcher stands aside for the
// focus inside a Popup, so that the pressed key is only captured and does not
// run the command that has it.
Dialog {
    id: root

    // The command the key is for, as the row names it.
    property string commandTitle: ""
    // The warning of a key that another command has; empty while capturing.
    property string conflict: ""
    // What roostd refused with, or the window found wrong with the key; empty
    // when nothing is.
    property string problem: ""
    // A write of the window is under way: no key is taken (the window drops it,
    // and the dialog says why), "Move key" waits.
    property bool busy: false

    // The user pressed a chord; `chord` is its text, as the table writes it.
    signal captured(string chord)
    // The user confirmed the warning; the window closes the dialog.
    signal confirmed

    objectName: "keyCaptureDialog"
    title: "Add key"
    parent: Overlay.overlay
    modal: true
    Overlay.modal: Rectangle {
        color: Roost.theme.scrim
    }
    width: Math.min(420, parent.width - 2 * Roost.theme.windowMargin)
    anchors.centerIn: Overlay.overlay
    closePolicy: Popup.CloseOnEscape
    padding: Roost.theme.panelPadding

    background: Rectangle {
        radius: Roost.theme.radiusCard
        color: Roost.theme.surface
        border.width: 1
        border.color: Roost.theme.line
    }

    header: Label {
        objectName: "keyCaptureTitle"
        text: root.title
        font: Roost.theme.groupFont
        elide: Text.ElideRight
        padding: Roost.theme.panelPadding
        bottomPadding: 0
    }

    // The keyboard starts on the area that takes the pressed keys.
    onAboutToShow: {
        conflict = "";
        problem = "";
        capture.forceActiveFocus();
    }

    // The warning has the keyboard on Cancel: a key pressed by mistake does
    // not do what it warns about.
    onConflictChanged: {
        if (conflict !== "") {
            cancelButton.forceActiveFocus(Qt.TabFocusReason);
        } else if (visible) {
            capture.forceActiveFocus();
        }
    }

    KeyChords {
        id: chords
    }

    contentItem: ColumnLayout {
        spacing: Roost.theme.space

        // Takes every pressed key while capturing; Escape is left to the
        // popup, which closes.
        Item {
            id: capture

            objectName: "keyCapture"
            Layout.fillWidth: true
            // 12 of the padding of a field of a form on each side; no frame
            // while the dialog shows the warning.
            implicitHeight: root.conflict === "" ? hint.implicitHeight + 24 : 0
            focus: true
            activeFocusOnTab: true
            // Hidden with the warning: the chain skips it then, and the ring is
            // Move key, Cancel. Explicit: on macOS Tab skips buttons unless
            // Full Keyboard Access is on.
            visible: root.conflict === ""
            KeyNavigation.tab: moveButton
            KeyNavigation.backtab: cancelButton
            Accessible.role: Accessible.EditableText
            Accessible.name: "Press the new key for " + root.commandTitle
            Keys.onPressed: event => {
                // Escape is left to the popup, which closes. Tab and Shift+Tab
                // are the way to the buttons, so they move the focus and are
                // not captured: not even for a row with `when`, where roostd
                // would take them as a key. A user who wants them on a command
                // writes them in keymap.json, which can bind them.
                const navigates = (event.key === Qt.Key_Tab || event.key === Qt.Key_Backtab) && (event.modifiers & ~Qt.ShiftModifier) === 0;
                if (event.key === Qt.Key_Escape || navigates) {
                    event.accepted = false;
                    return;
                }
                // Nothing reaches a control of the window: the key is the
                // user's answer, not a command.
                event.accepted = true;
                if (root.conflict !== "" || root.busy || event.isAutoRepeat) {
                    return;
                }
                const chord = chords.chordOf(event);
                if (chord !== "") {
                    root.captured(chord);
                }
            }

            // The frame of a field of a form: the hairline of `line`, which
            // the ring of the focus replaces while the area has the keyboard.
            Rectangle {
                objectName: "keyCaptureFrame"
                anchors.fill: parent
                visible: root.conflict === ""
                radius: Roost.theme.radiusControl
                color: Roost.theme.inputBackground
                border.width: capture.activeFocus ? Roost.theme.cursorRingWidth : 1
                border.color: capture.activeFocus ? Roost.theme.focus : Roost.theme.controlBorder
            }

            Label {
                id: hint

                objectName: "keyCaptureHint"
                anchors.fill: parent
                anchors.margins: 12
                wrapMode: Text.Wrap
                color: Roost.theme.textSecondary
                text: root.busy ? "Saving the key\u2026" : (root.conflict === "" ? "Press the new key for " + root.commandTitle + ". Tab goes to the buttons, Esc cancels." : "")
            }
        }

        Label {
            objectName: "keyConflict"
            Layout.fillWidth: true
            visible: text !== ""
            wrapMode: Text.Wrap
            color: Roost.theme.warning
            text: root.conflict
            // A warning that the user must hear when it appears: the focus is
            // on Cancel, not on the text.
            Accessible.role: Accessible.AlertMessage
            Accessible.name: text
            onTextChanged: shown => {
                if (shown !== "") {
                    Accessible.announce(shown, Accessible.Assertive);
                }
            }
        }

        Label {
            objectName: "keyProblem"
            Layout.fillWidth: true
            visible: text !== ""
            wrapMode: Text.Wrap
            color: Roost.theme.error
            textFormat: Text.PlainText
            text: root.problem
            Accessible.role: Accessible.AlertMessage
            Accessible.name: text
            onTextChanged: shown => {
                if (shown !== "") {
                    Accessible.announce(shown, Accessible.Assertive);
                }
            }
        }
    }

    footer: DialogButtonBox {
        padding: Roost.theme.panelPadding
        topPadding: 0
        spacing: Roost.theme.space
        background: null

        FormButton {
            id: moveButton

            objectName: "keyConflictConfirm"
            // The verb of the action (design.md §19): the key moves from the
            // command that holds it to this one.
            text: "Move key"
            primary: true
            visible: root.conflict !== ""
            enabled: !root.busy
            // Not AcceptRole, which closes the dialog: the window closes it
            // when the write has ended, or says in it why it failed.
            DialogButtonBox.buttonRole: DialogButtonBox.ActionRole
            onClicked: {
                // The button goes off while the write runs, and a disabled
                // item drops the keyboard to the window: Cancel takes it first.
                if (activeFocus) {
                    cancelButton.forceActiveFocus(Qt.TabFocusReason);
                }
                root.confirmed();
            }
            // Explicit: on macOS Tab skips buttons unless Full Keyboard Access is on.
            KeyNavigation.tab: cancelButton
            KeyNavigation.backtab: capture
        }

        FormButton {
            id: cancelButton

            objectName: "keyCaptureCancel"
            text: "Cancel"
            DialogButtonBox.buttonRole: DialogButtonBox.RejectRole
            onClicked: root.close()
            KeyNavigation.tab: capture
            KeyNavigation.backtab: moveButton
        }
    }
}
