import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Roost.Api

// "Report a Bug…": the user describes the problem, roost writes a zip with
// the logs and the description. Nothing leaves the machine: Show and Open
// work on a click only. The look is the one of the other dialogs (a card, the
// accepting button primary), derived from the style guide: no mockup.
Dialog {
    id: root

    // The window whose graphics API goes into about.txt; optional.
    property alias window: bugReport.window
    // Where the zip goes; empty: ~/.roost/bugreports. A test sets it.
    property alias outputDirectory: bugReport.outputDirectory
    // The C++ side; a test reads zipPath and error.
    readonly property alias report: bugReport
    // Whether the zip is written (the dialog then shows where).
    property bool done: false
    // The files that go in, apart from about.txt and description.txt.
    property var fileList: []

    // The text and the check of the form; a test fills them.
    property alias description: descriptionField.text
    property alias includeSettings: settingsBox.checked

    function refresh() {
        fileList = bugReport.files(settingsBox.checked);
    }

    // Writes the zip with the form as it is.
    function create() {
        // Create hides when the zip is written, and a hidden item drops the
        // keyboard to the window: Close takes it.
        const hadKeyboard = createButton.activeFocus;
        done = bugReport.create(descriptionField.text, settingsBox.checked);
        if (done && hadKeyboard) {
            cancelButton.forceActiveFocus(Qt.TabFocusReason);
        }
        // Each failure is heard, also one with the words of the one before: a
        // second press that fails the same way is not silent.
        if (!done) {
            errorText.announce(bugReport.error);
        }
    }

    objectName: "bugReportDialog"
    title: "Report a Bug"
    modal: true
    Overlay.modal: Rectangle {
        color: Roost.theme.scrim
    }
    width: Math.min(520, (Overlay.overlay ? Overlay.overlay.width : 520) - 2 * Roost.theme.windowMargin)
    // Never higher than the window less a margin on each side.
    height: Math.min(implicitHeight, (Overlay.overlay ? Overlay.overlay.height : implicitHeight) - 2 * Roost.theme.windowMargin)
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
        text: root.title
        font: Roost.theme.groupFont
        elide: Text.ElideRight
        padding: Roost.theme.panelPadding
        bottomPadding: 0
    }

    onAboutToShow: {
        done = false;
        bugReport.clearError();
        descriptionField.text = "";
        settingsBox.checked = false;
        scroll.contentItem.contentY = 0;
        refresh();
        descriptionField.forceActiveFocus();
    }

    BugReport {
        id: bugReport
    }

    // A Label that can be selected and copied: no frame, the font and the
    // color of a Label.
    component SelectableText: TextEdit {
        readOnly: true
        selectByMouse: true
        selectByKeyboard: true
        color: root.palette.windowText
        font: root.font
    }

    // The body scrolls to a control that takes the keyboard; `ring` is what the control draws outside of itself.
    function reveal(item, ring) {
        const flick = scroll.contentItem;
        const top = item.mapToItem(flick.contentItem, 0, 0).y - ring;
        const bottom = top + item.height + 2 * ring;
        if (top < flick.contentY) {
            flick.contentY = Math.max(0, top);
        } else if (bottom > flick.contentY + flick.height) {
            flick.contentY = Math.min(bottom - flick.height, flick.contentHeight - flick.height);
        }
    }

    // The body scrolls when the window is lower than the form: the buttons of
    // the footer stay in view.
    contentItem: ScrollView {
        id: scroll

        contentWidth: availableWidth
        clip: true
        ScrollBar.vertical: ScrollBar {}

        ColumnLayout {
            id: column

            // The bar lies over the body: its room is kept whether it shows or not.
            width: scroll.availableWidth - scroll.ScrollBar.vertical.width
            spacing: 8

            Label {
                id: askLabel

                text: "What went wrong?"
                visible: !root.done
            }

            ScrollView {
                id: descriptionScroll

                objectName: "descriptionScroll"
                ScrollBar.vertical: ScrollBar {}
                Layout.fillWidth: true
                // At a low window the field is no higher than the visible
                // body, so that its cursor is never under the edge of the
                // outer scroll; two lines are the floor.
                Layout.preferredHeight: Math.min(140, Math.max(2 * askLabel.implicitHeight, scroll.availableHeight - askLabel.height - column.spacing))
                visible: !root.done

                background: Rectangle {
                    radius: Roost.theme.radiusControl
                    color: Roost.theme.inputBackground
                    border.width: descriptionField.activeFocus ? Roost.theme.cursorRingWidth : 1
                    border.color: descriptionField.activeFocus ? Roost.theme.focus : Roost.theme.controlBorder
                }

                TextArea {
                    id: descriptionField

                    objectName: "descriptionField"
                    Accessible.name: "What went wrong?"
                    wrapMode: TextEdit.Wrap
                    leftPadding: 12
                    rightPadding: 12
                    selectionColor: Roost.theme.selection
                    selectedTextColor: Roost.theme.textStrong
                    background: null
                    onActiveFocusChanged: if (activeFocus) {
                        root.reveal(descriptionScroll, 0);
                        // Shift+Tab back: the label above the field stays in view.
                        root.reveal(askLabel, 0);
                    }
                    placeholderText: "Describe the problem and how to reproduce it"
                    // Explicit: on macOS Tab skips buttons unless Full Keyboard
                    // Access is on. One ring over the visible controls (the
                    // chain skips the hidden ones): the field, the box, the
                    // result buttons, Create, Cancel.
                    // Before the field: it would insert a tab character and
                    // keep the keyboard.
                    KeyNavigation.priority: KeyNavigation.BeforeItem
                    KeyNavigation.tab: settingsBox
                    KeyNavigation.backtab: cancelButton
                }
            }

            Label {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                text: "The zip will contain about.txt, description.txt and:"
                visible: !root.done
            }

            Repeater {
                model: root.fileList
                delegate: SelectableText {
                    required property var modelData

                    objectName: "fileEntry"
                    Layout.fillWidth: true
                    wrapMode: TextEdit.Wrap
                    text: "  " + modelData.text
                    visible: !root.done
                }
            }

            Label {
                objectName: "noLogsText"
                text: "  (no log files found)"
                visible: !root.done && root.fileList.length === 0
            }

            // The box is restyled by its own indicator and content, as PageCheckBox
            // of the notifications plugin does (the plugin cannot share it).
            CheckBox {
                id: settingsBox

                objectName: "includeSettingsBox"
                text: "Include settings"
                visible: !root.done
                implicitHeight: 34
                font: Roost.theme.rowFont
                spacing: 8
                onToggled: root.refresh()
                KeyNavigation.tab: showButton
                KeyNavigation.backtab: descriptionField
                onActiveFocusChanged: if (activeFocus)
                    root.reveal(settingsBox, 2 + Roost.theme.cursorRingWidth)
                // The files above the box change on toggle and move it.
                onYChanged: if (activeFocus)
                    root.reveal(settingsBox, 2 + Roost.theme.cursorRingWidth)

                indicator: Rectangle {
                    x: settingsBox.leftPadding
                    y: (settingsBox.height - height) / 2
                    implicitWidth: 20
                    implicitHeight: 20
                    radius: Roost.theme.radiusSmall
                    color: settingsBox.checked ? Roost.theme.primary : Roost.theme.inputBackground
                    border.width: 1
                    border.color: settingsBox.checked ? color : Roost.theme.textMuted

                    // Tabler Icons, icons/outline/check.svg (THIRD_PARTY_LICENSES).
                    Icon {
                        objectName: "settingsCheckMark"
                        anchors.centerIn: parent
                        visible: settingsBox.checked
                        size: 14
                        color: Roost.theme.primaryText
                        paths: '<path d="M5 12l5 5l10 -10"/>'
                    }

                    Rectangle {
                        objectName: "focusRing"
                        anchors.fill: parent
                        anchors.margins: -(2 + Roost.theme.cursorRingWidth)
                        visible: settingsBox.visualFocus
                        radius: Roost.theme.radiusSmall + 2 + Roost.theme.cursorRingWidth
                        color: "transparent"
                        border.width: Roost.theme.cursorRingWidth
                        border.color: Roost.theme.focus
                    }
                }
                contentItem: Text {
                    text: settingsBox.text
                    font: settingsBox.font
                    color: Roost.theme.text
                    verticalAlignment: Text.AlignVCenter
                    leftPadding: settingsBox.indicator.width + settingsBox.spacing
                }
                background: null
            }

            SelectableText {
                id: errorText

                objectName: "errorText"
                Layout.fillWidth: true
                wrapMode: TextEdit.Wrap
                color: Roost.theme.windowError
                text: bugReport.error
                visible: bugReport.error !== "" && !root.done
                // The error sits under the box, out of view in a low window.
                onVisibleChanged: if (visible)
                    root.reveal(errorText, 0)
                onYChanged: if (visible)
                    root.reveal(errorText, 0)

                // The scroll range grows after the item is placed: the reveal
                // of the placement alone is clamped by the old range.
                Connections {
                    target: scroll.contentItem

                    function onContentHeightChanged() {
                        if (errorText.visible) {
                            root.reveal(errorText, 0);
                        }
                    }
                }
                // An error that the user must hear when it comes: the focus is
                // not on it. `create` calls this at each failure, not at each
                // change of the text.
                Accessible.role: Accessible.AlertMessage
                Accessible.name: text

                function announce(message) {
                    if (message !== "") {
                        Accessible.announce(message, Accessible.Assertive);
                    }
                }
            }

            SelectableText {
                objectName: "zipPathText"
                Layout.fillWidth: true
                wrapMode: TextEdit.WrapAnywhere
                text: "Saved: " + bugReport.zipPath
                visible: root.done
                // The result, heard when the zip is written.
                onVisibleChanged: {
                    if (visible) {
                        Accessible.announce(text, Accessible.Polite);
                    }
                }
            }

            SelectableText {
                Layout.fillWidth: true
                wrapMode: TextEdit.Wrap
                text: "Send us the zip: open an issue and attach it."
                visible: root.done
            }

            // A Flow: at a narrow window the second button goes to the next line.
            Flow {
                Layout.fillWidth: true
                spacing: 8
                visible: root.done

                FormButton {
                    id: showButton

                    objectName: "showButton"
                    onActiveFocusChanged: if (activeFocus)
                        root.reveal(showButton, 2 + Roost.theme.cursorRingWidth)
                    text: Qt.platform.os === "osx" ? "Show in Finder" : "Show in Folder"
                    onClicked: bugReport.showInFolder()
                    KeyNavigation.tab: issueButton
                    KeyNavigation.backtab: settingsBox
                }

                FormButton {
                    id: issueButton

                    objectName: "issueButton"
                    onActiveFocusChanged: if (activeFocus)
                        root.reveal(issueButton, 2 + Roost.theme.cursorRingWidth)
                    text: "Open GitHub Issue"
                    onClicked: bugReport.openIssue(descriptionField.text)
                    KeyNavigation.tab: createButton
                    KeyNavigation.backtab: showButton
                }
            }
        }
    }

    footer: DialogButtonBox {
        padding: Roost.theme.panelPadding
        topPadding: 0
        spacing: 8
        background: null

        FormButton {
            id: createButton

            objectName: "createButton"
            text: "Create"
            primary: true
            visible: !root.done
            DialogButtonBox.buttonRole: DialogButtonBox.ActionRole
            onClicked: root.create()
            KeyNavigation.tab: cancelButton
            KeyNavigation.backtab: issueButton
        }

        FormButton {
            id: cancelButton

            objectName: "cancelButton"
            text: root.done ? "Close" : "Cancel"
            DialogButtonBox.buttonRole: DialogButtonBox.RejectRole
            onClicked: root.close()
            KeyNavigation.tab: descriptionField
            KeyNavigation.backtab: createButton
        }
    }
}
