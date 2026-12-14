import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Roost.Api
import RoostLogs

// The bottom panel of the log plugin (contributes.bottomPanels, design.md §6,
// "Журнал: панель и строка состояния"): the lines of roost.log and roostd.log,
// newest at the bottom, in the font of the terminal, and four filters above
// them: the lowest level, the file, the category and a part of the text. The
// lines are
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
// The model holds the newest lines of the files up to its ring and the list
// never asks it for older ones.
//
// Opening the panel marks what the status bar counts as seen
// (Roost.logs.markSeen(), design.md §5); the lines that come while it
// is open are counted again from zero.
//
// Keyboard: the panel is a focus scope that holds the first filter, so that
// takeKeyboard() (the command logs.togglePanel calls it when it opens the
// panel) and the focus commands of the layout land in the filter. Tab goes on
// through the filters to the list, which scrolls by Up, Down, PageUp,
// PageDown, Home and End and has the focus ring.
FocusScope {
    id: root

    objectName: "logPanel"

    // Set by the window before Component.onCompleted.
    property string pluginId
    // The area sets it: true while this panel is the one on screen.
    property bool shown: false
    // The list is at its end and stays there when lines come.
    property bool following: true

    readonly property alias logModel: logModel

    // Gives the keyboard to the panel: its first filter.
    function takeKeyboard() {
        forceActiveFocus();
    }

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
    // (design.md §9): a line of megabytes (the raw stderr of a
    // backend) would otherwise cost the GUI thread a layout of all of it, for
    // a row that shows one line of the width of the panel. A cut text ends
    // with an ellipsis.
    readonly property int maxLineChars: 2000

    function shownText(text) {
        const cut = text.length > maxLineChars;
        if (!cut) {
            return text.replace(/\n/g, " ");
        }
        // Not in the middle of a surrogate pair: a lone high surrogate shows as
        // a placeholder box.
        const last = text.charCodeAt(maxLineChars - 1);
        const end = last >= 0xD800 && last <= 0xDBFF ? maxLineChars - 1 : maxLineChars;
        return text.slice(0, end).replace(/\n/g, " ") + "…";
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
            focus: true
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
        activeFocusOnTab: true
        keyNavigationEnabled: false
        Accessible.role: Accessible.List
        Accessible.name: "Log lines"

        // The keys move the view by hand, so the movement is not one that the
        // list reports (`onMovementEnded`): follow mode is worked out here. A
        // key that is not a scroll key (or has a modifier: Cmd+J is the
        // window's) goes on.
        function scrollBy(dy) {
            const top = originY;
            const bottom = Math.max(top, originY + contentHeight - height);
            contentY = Math.max(top, Math.min(bottom, contentY + dy));
            root.following = isAtEnd();
        }

        Keys.onPressed: event => {
            // macOS adds the keypad modifier to the arrows, Home and End.
            if ((event.modifiers & ~Qt.KeypadModifier) !== Qt.NoModifier) {
                return;
            }
            switch (event.key) {
            case Qt.Key_Up:
                scrollBy(-lineMetrics.lineSpacing);
                break;
            case Qt.Key_Down:
                scrollBy(lineMetrics.lineSpacing);
                break;
            case Qt.Key_PageUp:
                scrollBy(-height);
                break;
            case Qt.Key_PageDown:
                scrollBy(height);
                break;
            case Qt.Key_Home:
                scrollBy(-contentHeight);
                break;
            case Qt.Key_End:
                scrollBy(contentHeight);
                break;
            default:
                return;
            }
            event.accepted = true;
        }

        FontMetrics {
            id: lineMetrics

            font: Roost.theme.terminalFont
        }

        // Follow mode is the user's: it ends or resumes when a movement of the
        // user (the wheel, a drag, a flick, the scroll bar) comes to rest, and
        // not when contentY changes: the list itself moves the view (to the end
        // for new lines, and while its delegates are made).
        //
        // Where the view is, worked out when asked: a handler of contentY runs
        // before the bindings that depend on it, so a property would still hold
        // the place before the move.
        function isAtEnd() {
            return contentHeight <= height || contentY + height >= contentHeight + originY - 1;
        }

        // A scroll to the end is queued: the delegates of new rows are made
        // after the model changes, and until it runs the list still shows its
        // old place (a top that is not the user's).
        property bool pinQueued: false

        function pin() {
            pinQueued = false;
            // The user is moving the view, or has left the end (a key scroll
            // after the pin was queued): it is not taken from them.
            if (root.following && !moving && !ScrollBar.vertical.pressed) {
                positionViewAtEnd();
            }
        }

        function queuePin() {
            if (!pinQueued) {
                pinQueued = true;
                Qt.callLater(pin);
            }
        }

        onMovementEnded: root.following = isAtEnd()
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

        Connections {
            target: logModel

            // A reset is a new filter (or a restart of the ring): the newest
            // lines again.
            function onModelReset() {
                root.following = true;
                list.queuePin();
            }

            // New lines come in at the end.
            function onRowsInserted(parent, first, last) {
                if (root.following) {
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
                // The always-on bar lies over the list: the line stops before it.
                width: parent.width - (list.contentHeight > list.height ? list.ScrollBar.vertical.width : 0)
                font: Roost.theme.terminalFont
                color: root.levelColor(row.level)
                elide: Text.ElideRight
                maximumLineCount: 1
                textFormat: Text.PlainText
                text: (row.time ? Qt.formatDateTime(row.time, "MM-dd HH:mm:ss.zzz") + " " : "") + (row.level !== "" ? row.level + " " : "") + row.source + " " + (row.category !== "" ? row.category + ": " : "") + root.shownText(row.text)
            }
        }
    }

    // The way to the end for the mouse (End is the keyboard's): shown while the
    // list is not following. A click scrolls there and follows again; the
    // button does not take the keyboard (the shared ToEndButton).
    ToEndButton {
        objectName: "logToEnd"
        text: "↓ To end"
        anchors.right: list.right
        anchors.bottom: list.bottom
        anchors.rightMargin: (list.ScrollBar.vertical ? list.ScrollBar.vertical.width : 0) + 8
        anchors.bottomMargin: 8
        visible: !root.following
        Accessible.name: "To end"
        onClicked: {
            root.following = true;
            list.positionViewAtEnd();
        }
    }

    // The ring of the list that has the keyboard, inside its edge (it does not
    // move the lines): `focus`, `cursorRingWidth`, as the ring of a row.
    Rectangle {
        objectName: "logListRing"
        anchors.fill: list
        visible: list.activeFocus
        radius: Roost.theme.radiusControl
        color: "transparent"
        border.width: Roost.theme.cursorRingWidth
        border.color: Roost.theme.focus
    }

    Label {
        objectName: "logEmpty"
        anchors.centerIn: list
        visible: logModel.loaded && list.count === 0
        text: logModel.total === 0 ? "The log is empty." : "No line matches the filters."
        font: Roost.theme.metaFont
        color: Roost.theme.textMuted
    }

    // The controls of the panel, in the light style (design.md §18).
    // The plugin does not import them from the shell: they follow the same
    // tokens as FormField and FormComboBox of the shell, lower (28) because a
    // bar of filters is not a form.
    component PanelField: TextField {
        implicitHeight: 28
        leftPadding: 12
        rightPadding: 12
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
            border.color: parent.activeFocus ? Roost.theme.focus : Roost.theme.controlBorder
        }
    }

    component PanelComboBox: ComboBox {
        id: combo

        implicitHeight: 28
        leftPadding: 12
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
            implicitHeight: Math.max(34, implicitContentHeight + topPadding + bottomPadding)
            leftPadding: 12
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
            border.color: Roost.theme.controlBorder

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
