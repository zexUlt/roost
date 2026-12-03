import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Roost.Api
import RoostLogs

// The bottom panel of the log plugin (contributes.bottomPanels, design
// 06-panels.md, "Журнал: панель и строка состояния"): the lines of roost.log and roostd.log, newest
// at the bottom, in the font of the terminal, and four filters above them: the
// lowest level, the file, the category and a part of the text. The lines are
// the rows of a LogModel (module RoostLogs) over Roost.logs.directory, the
// files the window and roostd write; nothing is read while the panel is not
// shown, so the area sets `shown`.
//
// Colours are tokens of the theme only: `textMuted` for D and I, `warning` for
// W, `error` for C and F, `text` for a line with no level (the raw stderr of a
// backend).
//
// Follow mode: while the list is at its end it stays there as lines come. A
// scroll up by the user stops it, and the list stays where it is; a scroll back
// to the end resumes it. A change of a filter shows the newest lines again.
// When the list is at its top and there are older lines in the files, it asks
// the model for a page of them (loadOlder); the lines it gets go in above what
// is on screen, and the view keeps its place.
//
// Opening the panel marks what the status bar counts as seen
// (Roost.logs.markSeen(), design 05-plugins.md); the lines that come while it
// is open are counted again from zero.
Item {
    id: root

    // Set by the window before Component.onCompleted.
    property string pluginId
    // The area sets it: true while this panel is the one on screen.
    property bool shown: false
    // The list is at its end and stays there when lines come.
    property bool following: true

    readonly property alias logModel: logModel

    onShownChanged: {
        if (shown) {
            Roost.logs.markSeen();
            following = true;
            list.queuePin();
        }
    }

    // The lowest level: [label, the letter the model takes]. An empty letter
    // lets every line in, those with no level too.
    readonly property var levelChoices: [
        {
            "text": "All levels",
            "value": ""
        },
        {
            "text": "Debug and up",
            "value": "D"
        },
        {
            "text": "Info and up",
            "value": "I"
        },
        {
            "text": "Warning and up",
            "value": "W"
        },
        {
            "text": "Error and up",
            "value": "C"
        }
    ]
    readonly property var sourceChoices: [
        {
            "text": "Both files",
            "value": ""
        },
        {
            "text": "roost.log",
            "value": "roost"
        },
        {
            "text": "roostd.log",
            "value": "roostd"
        }
    ]
    // The categories of the lines in the ring, and the one that is chosen even
    // when its last line has left the ring (the filter stays until the user
    // changes it).
    readonly property var categoryChoices: {
        const names = logModel.categories.slice();
        if (logModel.category !== "" && names.indexOf(logModel.category) < 0) {
            names.push(logModel.category);
            names.sort();
        }
        return [
            {
                "text": "All categories",
                "value": ""
            }
        ].concat(names.map(name => ({
                    "text": name,
                    "value": name
                })));
    }

    // The colour of a line by its level.
    function levelColor(level) {
        switch (level) {
        case "D":
        case "I":
            return Roost.theme.textMuted;
        case "W":
            return Roost.theme.warning;
        case "C":
        case "F":
            return Roost.theme.error;
        default:
            return Roost.theme.text;
        }
    }

    // The most characters of one line's text the delegate lays out
    // (docs/design/09-budgets.md): a line of megabytes (the raw stderr of a
    // backend) would otherwise cost the GUI thread a layout of all of it, for
    // a row that shows one line of the width of the panel. A cut text ends
    // with an ellipsis.
    readonly property int maxLineChars: 2000

    function shownText(text) {
        const cut = text.length > maxLineChars;
        return (cut ? text.slice(0, maxLineChars) : text).replace(/\n/g, " ") + (cut ? "…" : "");
    }

    function indexOfValue(choices, value) {
        const index = choices.findIndex(choice => choice.value === value);
        return index < 0 ? 0 : index;
    }

    LogModel {
        id: logModel

        objectName: "logModel"
        directory: Roost.logs.directory
        shown: root.shown
    }

    RowLayout {
        id: filters

        objectName: "logFilters"
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        anchors.margins: 8
        spacing: 8

        PanelComboBox {
            objectName: "logLevelFilter"
            Layout.preferredWidth: 150
            textRole: "text"
            valueRole: "value"
            model: root.levelChoices
            currentIndex: root.indexOfValue(root.levelChoices, logModel.minLevel)
            Accessible.name: "Lowest level"
            onActivated: logModel.minLevel = currentValue
        }

        PanelComboBox {
            objectName: "logSourceFilter"
            Layout.preferredWidth: 130
            textRole: "text"
            valueRole: "value"
            model: root.sourceChoices
            currentIndex: root.indexOfValue(root.sourceChoices, logModel.source)
            Accessible.name: "File"
            onActivated: logModel.source = currentValue
        }

        PanelComboBox {
            objectName: "logCategoryFilter"
            Layout.preferredWidth: 200
            textRole: "text"
            valueRole: "value"
            model: root.categoryChoices
            currentIndex: root.indexOfValue(root.categoryChoices, logModel.category)
            Accessible.name: "Category"
            onActivated: logModel.category = currentValue
        }

        PanelField {
            objectName: "logTextFilter"
            Layout.fillWidth: true
            placeholderText: "Filter by text"
            text: logModel.text
            Accessible.name: "Text"
            onTextEdited: logModel.text = text
        }
    }

    ListView {
        id: list

        objectName: "logList"
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: filters.bottom
        anchors.bottom: parent.bottom
        anchors.topMargin: 8
        anchors.leftMargin: 8
        anchors.rightMargin: 8
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        reuseItems: true
        model: logModel

        // Follow mode is the user's: it ends or resumes when a movement of the
        // user (the wheel, a drag, a flick, the scroll bar) comes to rest, and
        // not when contentY changes: the list itself moves the view (to the end
        // for new lines, to keep the line that is read when older ones come in
        // above it, and while its delegates are made).
        //
        // Where the view is, worked out when asked: a handler of contentY runs
        // before the bindings that depend on it, so a property would still hold
        // the place before the move.
        function isAtEnd() {
            return contentHeight <= height || contentY + height >= contentHeight + originY - 1;
        }
        function isAtTop() {
            return contentY <= originY + 1;
        }
        // The first row on screen, and how many rows there were, when lines
        // were put above it.
        property int topIndex: 0
        property int rowsBefore: 0
        // The row to bring back to the top edge once the list has the new rows
        // (-1: none waits).
        property int restoreRow: -1

        function restore() {
            if (restoreRow >= 0) {
                const row = restoreRow;
                restoreRow = -1;
                positionViewAtIndex(row, ListView.Beginning);
            }
            askForOlder();
        }

        // A scroll to the end is queued: the delegates of new rows are made
        // after the model changes, and until it runs the list still shows its
        // old place (a top that is not the user's).
        property bool pinQueued: false

        function pin() {
            pinQueued = false;
            // The user is moving the view: it is not taken from them.
            if (!moving && !ScrollBar.vertical.pressed) {
                positionViewAtEnd();
            }
            // Few lines, all on screen: older ones fill the rest.
            askForOlder();
        }

        function queuePin() {
            if (!pinQueued) {
                pinQueued = true;
                Qt.callLater(pin);
            }
        }

        onMovementEnded: root.following = isAtEnd()
        onContentYChanged: askForOlder()
        // The list got shorter (the divider dragged down, the window made
        // smaller) while following: the end moved away from the view, and the
        // newest lines would stay hidden until the next line came.
        onHeightChanged: {
            if (root.following) {
                queuePin();
            }
        }

        ScrollBar.vertical: ScrollBar {
            // The bar moves the view without a movement of the list.
            onPressedChanged: {
                if (!pressed) {
                    root.following = list.isAtEnd();
                }
            }
        }

        // At the top, with older lines in the files: the model reads a page.
        function askForOlder() {
            if (!pinQueued && restoreRow < 0 && isAtTop() && logModel.loaded && logModel.canLoadOlder && !logModel.loadingOlder) {
                logModel.loadOlder();
            }
        }

        // The model finished a page and the list is still at its top (a narrow
        // filter that took few lines): the next one.
        Connections {
            target: logModel

            function onLoadingOlderChanged() {
                list.askForOlder();
            }

            function onCanLoadOlderChanged() {
                list.askForOlder();
            }

            // A reset is a new filter (or a restart of the ring): the newest
            // lines again.
            function onModelReset() {
                root.following = true;
                list.queuePin();
            }

            function onLoadedChanged() {
                list.askForOlder();
            }

            function onRowsAboutToBeInserted(parent, first, last) {
                list.rowsBefore = list.count;
                if (list.restoreRow < 0) {
                    list.topIndex = Math.max(0, list.indexAt(0, list.contentY + 1));
                }
            }

            function onRowsInserted(parent, first, last) {
                if (first === 0 && list.rowsBefore > 0) {
                    // Older lines above the ones on screen: the view goes back
                    // to the line it showed, whether the user is still moving
                    // it or not. After the list has taken the rows in: its own
                    // slot of this signal may run later than this one.
                    list.restoreRow = (list.restoreRow < 0 ? list.topIndex : list.restoreRow) + last - first + 1;
                    Qt.callLater(list.restore);
                } else if (root.following) {
                    list.queuePin();
                }
            }
        }

        delegate: Item {
            id: row

            required property var time
            required property string level
            required property string source
            required property string category
            required property string text

            width: ListView.view.width
            height: line.implicitHeight

            Text {
                id: line

                objectName: "logLine"
                width: parent.width
                font: Roost.theme.terminalFont
                color: root.levelColor(row.level)
                elide: Text.ElideRight
                maximumLineCount: 1
                textFormat: Text.PlainText
                text: (row.time ? Qt.formatDateTime(row.time, "MM-dd HH:mm:ss.zzz") + " " : "") + (row.level !== "" ? row.level + " " : "") + row.source + " " + (row.category !== "" ? row.category + ": " : "") + root.shownText(row.text)
            }
        }
    }

    Label {
        objectName: "logEmpty"
        anchors.centerIn: list
        visible: logModel.loaded && list.count === 0
        text: logModel.total === 0 ? "The log is empty." : "No line matches the filters."
        font: Roost.theme.metaFont
        color: Roost.theme.textMuted
    }

    // The controls of the panel, in the light style (docs/design/18-style.md).
    // The plugin does not import them from the shell: they follow the same
    // tokens as FormField and FormComboBox of the shell, lower (28) because a
    // bar of filters is not a form.
    component PanelField: TextField {
        implicitHeight: 28
        leftPadding: 10
        rightPadding: 10
        topPadding: 0
        bottomPadding: 0
        font: Roost.theme.uiFont
        color: Roost.theme.text
        placeholderTextColor: Roost.theme.textMuted
        selectionColor: Roost.theme.selection
        selectedTextColor: Roost.theme.textStrong

        background: Rectangle {
            radius: Roost.theme.radiusControl
            color: Roost.theme.inputBackground
            border.width: parent.activeFocus ? Roost.theme.cursorRingWidth : 1
            border.color: parent.activeFocus ? Roost.theme.focus : Roost.theme.line
        }
    }

    component PanelComboBox: ComboBox {
        id: combo

        implicitHeight: 28
        leftPadding: 10
        topPadding: 0
        bottomPadding: 0
        font: Roost.theme.uiFont

        contentItem: Text {
            leftPadding: 0
            rightPadding: combo.indicator.width + combo.spacing
            text: combo.displayText
            font: combo.font
            color: Roost.theme.text
            elide: Text.ElideRight
            verticalAlignment: Text.AlignVCenter
        }

        delegate: ItemDelegate {
            required property int index

            width: ListView.view ? ListView.view.width : combo.width
            implicitHeight: Math.max(30, implicitContentHeight + topPadding + bottomPadding)
            leftPadding: 10
            highlighted: combo.highlightedIndex === index
            font: Roost.theme.rowFont
            text: combo.textAt(index)

            contentItem: Text {
                text: parent.text
                font: parent.font
                elide: Text.ElideRight
                verticalAlignment: Text.AlignVCenter
                color: Roost.theme.text
            }

            background: Rectangle {
                radius: Roost.theme.radiusControl
                color: parent.highlighted ? Roost.theme.hoverBackground : "transparent"
            }
        }

        background: Rectangle {
            radius: Roost.theme.radiusControl
            color: Roost.theme.inputBackground
            border.width: 1
            border.color: Roost.theme.line

            Rectangle {
                anchors.fill: parent
                anchors.margins: -(2 + Roost.theme.cursorRingWidth)
                visible: combo.visualFocus
                radius: Roost.theme.radiusControl + 2 + Roost.theme.cursorRingWidth
                color: "transparent"
                border.width: Roost.theme.cursorRingWidth
                border.color: Roost.theme.focus
            }
        }

        popup: Popup {
            y: combo.height + 2
            width: combo.width
            implicitHeight: Math.min(contentItem.implicitHeight + 2 * padding, 300)
            padding: 4

            contentItem: ListView {
                clip: true
                implicitHeight: contentHeight
                model: combo.popup.visible ? combo.delegateModel : null
                currentIndex: combo.highlightedIndex
                spacing: Roost.theme.rowGap
            }

            background: Rectangle {
                radius: Roost.theme.radiusControl
                color: Roost.theme.surface
                border.width: 1
                border.color: Roost.theme.line
            }
        }
    }
}
