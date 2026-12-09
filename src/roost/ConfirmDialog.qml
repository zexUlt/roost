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

    // The user pressed the main button; the dialog closes after it.
    signal confirmed

    objectName: "confirmDialog"
    parent: Overlay.overlay
    modal: true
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
    onAboutToShow: cancelButton.forceActiveFocus()

    // The Label is in a ColumnLayout, not the dialog's bare content: a
    // wrapping Label assigned as the content on its own, with the width
    // bound to the live width of the overlay, makes Qt report a binding
    // loop on implicitHeight (text wrapped at a width that depends on the
    // implicit size that the wrap itself produces); a Layout resolves the
    // two in one pass instead. BugReportDialog and LinkEditor have no such
    // loop because their content is already a ColumnLayout.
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
            objectName: "confirmButton"
            text: root.confirmText
            primary: true
            DialogButtonBox.buttonRole: DialogButtonBox.AcceptRole
            onClicked: {
                root.confirmed();
                root.close();
            }
            Keys.onReturnPressed: clicked()
            Keys.onEnterPressed: clicked()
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
        }
    }
}
