import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// The one row of a settings page (21-ui.md, "Настройки"): the name and the help
// on the left (the help is at most 80 characters wide), the control or controls
// of the row, each of its own width, on the right, and after them the slot of
// the reset button. The slot has its width whether the button shows or not, so
// the controls of all rows end on one line and do not move when a value
// changes. A changed row (`modified`) shows the word "Modified" after its name
// and the button; the button emits `reset`. Narrower than the row needs, the
// control goes under the text, and so do the controls of the other rows of its
// group. What is put inside is the control; `footer` is
// whatever goes under the whole row (a problem of the theme, swatches).
//
// The row takes part in the search of the settings window (21-ui.md,
// "Настройки"): once it is on a window that has `registerRow`, it tells the
// window its `title`, `help` and `keywords`, and while a query is typed it
// is shown only if every word of the query is in them, the matches marked
// with `searchMatch`. A page of a plugin needs no schema for it.
Item {
    id: row

    property string title: ""
    property string help: ""
    // More words that find the row, apart from the title and the help.
    property string keywords: ""
    // The row has a place on the page for the user now. A row that is not
    // there (a beta channel that the build has no use for) is not found:
    // it is not shown, whatever the query. Not `visible`: the search hides
    // the rows that do not match by it, and a binding of a page to `visible`
    // would take that over.
    property bool present: true
    // A row of a page that is a setting takes part in the search; a row that
    // is a line of a list of commands (the Keys page) does not.
    property bool searchable: true
    // The value differs from the default: the word and the button show.
    property bool modified: false
    // The control that the keyboard goes to when the button has it and goes.
    property Item returnTo: null
    property string resetTip: "Reset to default"
    property color helpColor: Roost.theme.textMuted
    property font helpFont: Roost.theme.metaFont
    property bool resetEnabled: true
    // Where the reset button stands against the control: the centre, or the
    // first line of a control of many lines.
    property int resetAlignment: Qt.AlignVCenter
    property string resetLabel: "Reset " + title
    // The names that a test or a screen reader finds the parts by.
    property string titleName: "settingTitle"
    property string helpName: "settingHelp"
    property string modifiedName: "settingModified"
    property string slotName: "settingResetSlot"
    property string resetName: "settingReset"
    default property alias control: controlBox.data
    property alias footer: footerBox.data
    readonly property alias titleLabel: titleText
    readonly property alias helpLabel: helpText
    readonly property alias modifiedLabel: modifiedText
    readonly property alias resetSlot: slot
    readonly property alias resetButton: resetButton_
    // The box of the control or controls, for a caller that measures them.
    readonly property alias controlArea: controlBox
    // The least width of the text: 24 average characters of the help font (a
    // few words a line; the font sets it, not a number of pixels). The width of
    // the reset slot, the room round the row and between its parts.
    readonly property real textMinimum: Math.ceil(24 * helpMetrics.averageCharacterWidth)
    readonly property real slotWidth: 28
    readonly property real padding: 12
    readonly property real gap: 16
    // What a row of one line needs besides the control: for a caller that
    // works out how much a control may have.
    readonly property real chrome: 2 * padding + textMinimum + gap + controlBox.spacing + slotWidth
    // A help of one short line stays on one line: the row goes narrow before
    // it wraps. A longer help takes what is left after the control and wraps
    // beside it, down to `textMinimum`.
    readonly property real shortHelp: 250
    readonly property real textNeed: Math.max(textMinimum, Math.ceil(titleText.implicitWidth) + 8 + Math.ceil(modifiedText.implicitWidth), helpText.implicitWidth <= shortHelp ? Math.ceil(helpText.implicitWidth) : 0)
    readonly property bool wantsNarrow: width < chrome - textMinimum + textNeed + controlBox.implicitWidth
    // The form is the group's: if any row of a group goes narrow, all do, so
    // one card never mixes the two forms.
    readonly property bool narrow: wantsNarrow || (row.parent?.groupNarrow ?? false)
    // The least width of the control, when it can be narrower than its
    // preferred one (-1: it cannot). Not read from the attached `Layout` of
    // the control: the read of a child that is already gone crashes while the
    // row is torn down.
    property real controlLeast: -1
    readonly property real controlMinimum: controlLeast >= 0 ? controlLeast : controlBox.implicitWidth

    // The width the row has, or would have if it were shown: a caller that
    // asks `leastBottom` of a row of a page that is not shown sets it.
    property real measureWidth: width
    // The bottom of the control, from the top of the row, at `measureWidth`:
    // beside the text or under it, as the row would go, and the help wrapped at
    // that width (`measuredHelp`). For a caller that keeps the first control in
    // sight; it does not depend on the row being laid out or shown.
    readonly property bool measuredNarrow: measureWidth < chrome - textMinimum + textNeed + controlBox.implicitWidth || (row.parent?.groupNarrow ?? false)
    readonly property real leastBottom: {
        const text = titleText.implicitHeight + (help !== "" ? textBox.spacing + measuredHelp.implicitHeight : 0);
        return padding + (measuredNarrow ? text + 8 + controlBox.implicitHeight : Math.max(text, controlBox.implicitHeight));
    }

    // The words of the query of the window, in lower case, none when there is
    // no query. The row is found if each is in its title, help or keywords.
    readonly property bool isSettingsRow: true
    readonly property var searchWords: searchable ? (Window.window?.searchWords ?? []) : []
    readonly property bool found: {
        if (!present) {
            return false;
        }
        if (searchWords.length === 0) {
            return true;
        }
        // Hidden by its author (or by a group or page of the author's): not a
        // result. The search never sets `visible`, so it does not hide itself.
        if (!visible) {
            return false;
        }
        const text = (title + "\n" + help + "\n" + keywords).toLowerCase();
        return searchWords.every(word => text.includes(word));
    }
    // Found, with a query: the title and the help show the matches.
    readonly property bool marked: searchWords.length > 0 && found
    // The row that Enter of the search field goes to.
    readonly property bool current: searchWords.length > 0 && (Window.window?.activeResult ?? null) === row
    // The window that the row told about itself.
    property var reportedTo: null

    // Tells the window (the settings window has `registerRow`) that the row
    // is there, or that it is gone (`window` null).
    function reportTo(window) {
        const target = searchable && window && typeof window.registerRow === "function" ? window : null;
        if (target === reportedTo) {
            return;
        }
        if (reportedTo) {
            reportedTo.unregisterRow(row);
        }
        reportedTo = target;
        if (target) {
            target.registerRow(row);
        }
    }

    // The control that the keyboard goes to from the search: `returnTo`, else
    // the first control of the row that takes the keyboard by Tab, in the
    // control box, else in the footer.
    function firstControl() {
        if (returnTo && returnTo.visible && returnTo.enabled) {
            return returnTo;
        }
        const walk = item => {
            for (const child of item.children) {
                if (child.visible && child.enabled && child.activeFocusOnTab) {
                    return child;
                }
                const inner = walk(child);
                if (inner) {
                    return inner;
                }
            }
            return null;
        };
        return walk(controlBox) ?? walk(footerBox);
    }

    Window.onWindowChanged: row.reportTo(Window.window)
    Component.onCompleted: row.reportTo(Window.window)
    Component.onDestruction: row.reportTo(null)

    signal reset
    // The keyboard was taken from the button by `returnTo`.
    signal focusReturned

    Layout.fillWidth: true
    // Narrow, the control is under the text: the row is as wide as the wider.
    readonly property real leastWidth: 2 * padding + Math.max(textMinimum, controlMinimum + controlBox.spacing + slotWidth)
    Layout.minimumWidth: leastWidth
    // A row that the query does not find takes no room and shows nothing.
    implicitHeight: found ? grid.implicitHeight + 2 * padding : 0
    visible: present

    // The row that Enter of the search goes to: the fill of a selected row. No
    // ring: the keyboard is in the search field, and only it has the ring.
    Rectangle {
        objectName: "settingCursor"
        anchors.fill: parent
        visible: row.current
        radius: Roost.theme.radiusControl
        color: Roost.theme.selectedBackground
    }

    Rectangle {
        objectName: "settingSeparator"
        width: parent.width
        height: 1
        // Not above the first row of its group.
        visible: row.found && row.y > 0
        color: Roost.theme.line
    }

    FontMetrics {
        id: helpMetrics

        font: row.helpFont
    }

    // Not shown: the help as it wraps in the text column of `measureWidth`.
    Label {
        id: measuredHelp

        visible: false
        width: Math.min(Math.ceil(80 * helpMetrics.averageCharacterWidth), row.measureWidth - 2 * row.padding - (row.measuredNarrow ? 0 : row.gap + controlBox.implicitWidth + controlBox.spacing + row.slotWidth))
        wrapMode: helpText.wrapMode
        font: row.helpFont
        text: row.help
    }

    GridLayout {
        id: grid

        anchors.fill: parent
        anchors.margins: row.padding
        visible: row.found
        columns: row.narrow ? 1 : 2
        columnSpacing: row.gap
        // The gaps under the text and above the footer are the margins of
        // those, so that what is empty takes no gap.
        rowSpacing: 0

        ColumnLayout {
            id: textBox

            Layout.fillWidth: true
            Layout.minimumWidth: row.textMinimum
            Layout.alignment: Qt.AlignVCenter | Qt.AlignLeft
            spacing: 2

            RowLayout {
                Layout.fillWidth: true
                spacing: 8

                Label {
                    id: titleText

                    objectName: row.titleName
                    Layout.fillWidth: true
                    Layout.maximumWidth: Math.ceil(implicitWidth)
                    wrapMode: Text.Wrap
                    textFormat: row.marked ? Text.RichText : Text.AutoText
                    text: row.marked ? (Window.window?.markup(row.title) ?? row.title) : row.title
                    Accessible.name: row.title
                }

                // The word, not only the colour or the button: a changed value
                // is told in text.
                Label {
                    id: modifiedText

                    objectName: row.modifiedName
                    visible: row.modified
                    color: Roost.theme.textMuted
                    font: Roost.theme.metaFont
                    text: "Modified"
                }
            }

            Label {
                id: helpText

                objectName: row.helpName
                // At most 80 characters wide (21-ui.md, "Шрифт").
                Layout.fillWidth: true
                Layout.maximumWidth: Math.ceil(80 * helpMetrics.averageCharacterWidth)
                visible: text !== ""
                wrapMode: Text.WrapAtWordBoundaryOrAnywhere
                color: row.helpColor
                font: row.helpFont
                textFormat: row.marked ? Text.RichText : Text.AutoText
                text: row.marked ? (Window.window?.markup(row.help) ?? row.help) : row.help
                Accessible.name: row.help
            }
        }

        RowLayout {
            // Narrow, the control may be squeezed down to its least width (a
            // combo box) when the column is narrower than it prefers.
            Layout.fillWidth: row.narrow
            Layout.topMargin: row.narrow ? 8 : 0
            Layout.alignment: row.narrow ? (Qt.AlignLeft | Qt.AlignVCenter) : (Qt.AlignRight | Qt.AlignVCenter)
            spacing: controlBox.spacing

            RowLayout {
                id: controlBox

                spacing: 8
            }

            // The place of the button, kept while it is not shown. What is not
            // visible takes no click and no Tab and is not announced.
            Item {
                id: slot

                objectName: row.slotName
                Layout.preferredWidth: row.slotWidth
                Layout.minimumWidth: row.slotWidth
                Layout.preferredHeight: row.slotWidth
                Layout.alignment: row.resetAlignment

                ResetButton {
                    id: resetButton_

                    objectName: row.resetName
                    width: parent.width
                    visible: row.modified
                    returnTo: row.returnTo
                    tip: row.resetTip
                    enabled: row.resetEnabled
                    Accessible.name: row.resetLabel
                    onClicked: row.reset()
                    onFocusReturned: row.focusReturned()
                }
            }
        }

        ColumnLayout {
            id: footerBox

            Layout.columnSpan: row.narrow ? 1 : 2
            Layout.fillWidth: true
            // Always shown: what is put in is hidden by its own `visible`, and
            // a hidden box would never show it again. Empty, it takes no room.
            Layout.topMargin: implicitHeight > 0 ? 8 : 0
            spacing: 4
        }
    }
}
