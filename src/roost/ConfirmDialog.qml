import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Roost.Api

// A yes/no question before something that cannot be taken back at once: a
// title, a text, the main button with the label of the action and Cancel.
// Escape and Cancel decline; Enter presses the button that has the keyboard
// (Cancel at first). The dialog changes nothing itself: the main
// button is `confirmed`. The look is the one of the other dialogs (a card, the
// accepting button primary), see design.md §18.
Dialog {
    id: root

    // The question, under the title.
    property string text: ""
    // The label of the main button: the action, not "OK".
    property string confirmText: "OK"
    // The action cannot be taken back: the main button is the red one.
    property bool destructive: false

    // The user pressed the main button; the dialog closes after it.
    signal confirmed

    objectName: "confirmDialog"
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
        objectName: "confirmTitle"
        text: root.title
        font: Roost.theme.headingFont
        elide: Text.ElideRight
        padding: Roost.theme.panelPadding
        bottomPadding: 0
    }

    // The keyboard starts on Cancel: a key pressed by mistake does not do
    // what the dialog warns about.
    // TabFocusReason: only that reason (or Backtab, Shortcut) lights the ring
    // of the focus (`visualFocus`); the plain one leaves the button unmarked.
    onAboutToShow: cancelButton.forceActiveFocus(Qt.TabFocusReason)

    // A bare wrapping Label as contentItem gave a binding loop on implicitHeight; a Layout does not.
    contentItem: ColumnLayout {
        Label {
            objectName: "confirmText"
            Layout.fillWidth: true
            text: root.text
            wrapMode: Text.Wrap
        }
    }

    footer: DialogButtonBox {
        padding: Roost.theme.panelPadding
        topPadding: 0
        spacing: 8
        background: null

        FormButton {
            id: confirmButton

            objectName: "confirmButton"
            text: root.confirmText
            primary: !root.destructive
            destructive: root.destructive
            DialogButtonBox.buttonRole: DialogButtonBox.AcceptRole
            onClicked: {
                root.confirmed();
                root.close();
            }
            Keys.onReturnPressed: clicked()
            Keys.onEnterPressed: clicked()
            // Explicit: on macOS Tab skips buttons unless Full Keyboard Access is on.
            KeyNavigation.tab: cancelButton
            KeyNavigation.backtab: cancelButton
        }

        FormButton {
            id: cancelButton

            objectName: "cancelButton"
            text: "Cancel"
            DialogButtonBox.buttonRole: DialogButtonBox.RejectRole
            onClicked: root.close()
            // The style's button answers Space only: Enter on Cancel declines.
            Keys.onReturnPressed: clicked()
            Keys.onEnterPressed: clicked()
            KeyNavigation.tab: confirmButton
            KeyNavigation.backtab: confirmButton
        }
    }
}
