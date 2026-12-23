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
// "Wrap lines" (off by default) breaks a long line into rows; off, a line is
// one row and the list scrolls sideways. The choice is `view.wrap` of the
// document `logs` of the store, written only after the document has been read.
//
// Opening the panel marks what the status bar counts as seen
// (Roost.logs.markSeen(), design.md §5); the lines that come while it
// is open are counted again from zero.
//
// Keyboard: the panel is a focus scope that holds the first filter, so that
// takeKeyboard() (the command logs.togglePanel calls it when it opens the
// panel) and the focus commands of the layout land in the filter. Tab goes on
// through the filters and the switch to the list, which scrolls by Up, Down,
// PageUp, PageDown, Home and End (Left and Right too while lines are not
// wrapped) and has the focus ring.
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

    // Long lines break into rows; off, the list scrolls sideways.
    property bool wrap: false
    // The document of the store has been read over this connection.
    property bool storeRead: false
    // The choice was made here and is not in the store yet.
    property bool wrapUnsaved: false

    // Switches the mode and keeps the place: the end while following, else
    // the row at the top.
    function applyWrap(value) {
        wrapSwitch.checked = value;
        if (wrap === value) {
            return;
        }
        const top = following ? -1 : list.indexAt(1, list.contentY + 1);
        list.cancelFlick();
        wrap = value;
        list.contentX = list.originX;
        list.forceLayout();
        if (following) {
            list.queuePin();
        } else if (top >= 0) {
            list.positionViewAtIndex(top, ListView.Beginning);
            following = list.isAtEnd();
        }
    }

    function saveWrap() {
        if (!storeRead) {
            return;
        }
        wrapUnsaved = false;
        Roost.store.patch(pluginId, {
            "view": {
                "wrap": wrap
            }
        }, error => {
            if (error) {
                root.wrapUnsaved = true;
                console.warn("logs: the choice of wrapping was not saved:", error.message);
            }
        });
    }

    // A choice made before the document came wins over it, and is written now.
    function readStore() {
        if (Roost.store === null || !Roost.connected) {
            return;
        }
        Roost.store.get(pluginId, (error, result) => {
            // An answer that comes after the connection went is of the old one.
            if (error || !Roost.connected) {
                return;
            }
            root.storeRead = true;
            if (root.wrapUnsaved) {
                root.saveWrap();
            } else {
                root.applyWrap(result?.document?.view?.wrap === true);
            }
        });
    }

    Component.onCompleted: readStore()

    Connections {
        target: Roost

        function onConnectedChanged() {
            if (Roost.connected) {
                root.readStore();
            } else {
                root.storeRead = false;
            }
        }
    }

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
    // a row of at most a few screens. A cut text ends with an ellipsis, in
    // both modes.
    readonly property int maxLineChars: 2000

    function shownText(text) {
        const cut = text.length > maxLineChars;
        if (!cut) {
            return oneRow(text);
        }
        // Not in the middle of a surrogate pair: a lone high surrogate shows as
        // a placeholder box.
        const last = text.charCodeAt(maxLineChars - 1);
        const end = last >= 0xD800 && last <= 0xDBFF ? maxLineChars - 1 : maxLineChars;
        return oneRow(text.slice(0, end)) + "…";
    }

    // Text breaks a row at U+2028 too.
    function oneRow(text) {
        return text.replace(/[\n\u2028]/g, " ");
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

    FontMetrics {
        id: filterMetrics

        font: Roost.theme.uiFont
    }

    // The three boxes and the field of the text in one row while they fit
    // whole at the font; the field goes under the boxes when they do not, so
    // that a large font cuts neither the choices nor the placeholder.
    GridLayout {
        id: filters

        // The field in its least: the placeholder and the paddings.
        readonly property real textLeast: {
            void filterMetrics.font;
            return Math.ceil(filterMetrics.advanceWidth(textFilter.placeholderText)) + textFilter.leftPadding + textFilter.rightPadding;
        }
        readonly property bool oneRow: levelFilter.Layout.preferredWidth + sourceFilter.Layout.preferredWidth + categoryFilter.Layout.preferredWidth + textLeast + wrapSwitch.implicitWidth + 4 * columnSpacing <= width

        objectName: "logFilters"
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        anchors.margins: Roost.theme.space
        columns: oneRow ? 5 : 3
        columnSpacing: Roost.theme.space
        rowSpacing: Roost.theme.space

        RoostComboBox {
            id: levelFilter
            minHeight: Roost.theme.iconButtonSize
            topPadding: 0
            bottomPadding: 0

            objectName: "logLevelFilter"
            focus: true
            Layout.preferredWidth: Math.max(150, widestWidth)
            Layout.fillWidth: !filters.oneRow
            textRole: "text"
            valueRole: "value"
            model: root.levelChoices
            currentIndex: root.indexOfValue(root.levelChoices, logModel.minLevel)
            Accessible.name: "Lowest level"
            onActivated: logModel.minLevel = currentValue
        }

        RoostComboBox {
            id: sourceFilter
            minHeight: Roost.theme.iconButtonSize
            topPadding: 0
            bottomPadding: 0

            objectName: "logSourceFilter"
            Layout.preferredWidth: Math.max(130, widestWidth)
            Layout.fillWidth: !filters.oneRow
            textRole: "text"
            valueRole: "value"
            model: root.sourceChoices
            currentIndex: root.indexOfValue(root.sourceChoices, logModel.source)
            Accessible.name: "File"
            onActivated: logModel.source = currentValue
        }

        RoostComboBox {
            id: categoryFilter
            minHeight: Roost.theme.iconButtonSize
            topPadding: 0
            bottomPadding: 0

            objectName: "logCategoryFilter"
            Layout.preferredWidth: Math.max(200, widestWidth)
            Layout.fillWidth: !filters.oneRow
            textRole: "text"
            valueRole: "value"
            model: root.categoryChoices
            currentIndex: root.indexOfValue(root.categoryChoices, logModel.category)
            Accessible.name: "Category"
            onActivated: logModel.category = currentValue
        }

        RoostField {
            id: textFilter
            minHeight: Roost.theme.iconButtonSize
            topPadding: 0
            bottomPadding: 0

            objectName: "logTextFilter"
            Layout.fillWidth: true
            Layout.columnSpan: filters.oneRow ? 1 : 2
            placeholderText: "Filter by text"
            text: logModel.text
            Accessible.name: "Text"
            onTextEdited: logModel.text = text
        }

        RoostSwitch {
            id: wrapSwitch

            objectName: "logWrapSwitch"
            minHeight: Roost.theme.iconButtonSize
            text: "Wrap lines"
            ToolTip.text: "Break long lines instead of scrolling sideways"
            ToolTip.visible: hovered || visualFocus
            ToolTip.delay: 600
            onToggled: {
                root.wrapUnsaved = true;
                root.applyWrap(checked);
                root.saveWrap();
            }
        }
    }

    ListView {
        id: list

        objectName: "logList"
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: filters.bottom
        anchors.bottom: parent.bottom
        // The room of the bar below, so that it does not lie on the last line.
        anchors.bottomMargin: sideways ? sidewaysBar.height + Roost.theme.cursorRingWidth + 2 * Roost.theme.spaceSmall : 0
        anchors.topMargin: Roost.theme.space
        anchors.leftMargin: Roost.theme.space
        anchors.rightMargin: Roost.theme.space
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        reuseItems: true
        // No delegates made ahead: the view makes those asynchronously, and a
        // reset of the model that leaves fewer rows (a filter) makes it cancel
        // the one in the making by its old index, which Qt warns about
        // (QQuickItemViewPrivate::clear, qquickitemview.cpp). A line is one
        // Text: it is made in the frame that shows it.
        cacheBuffer: 0
        model: logModel

        // The widest line the list has made since the last reset or change of
        // the font. The model is not walked for the width, which would lay out
        // every line of the ring at each update: a line that is on screen has
        // been made, so its end is always reachable. So the range grows as
        // longer lines come into view, and stays after they leave the ring.
        property real longestSeen: 0
        readonly property bool sideways: !root.wrap && contentWidth > width
        function noteWidth(width) {
            longestSeen = Math.max(longestSeen, Math.ceil(width));
        }
        // The widths of another font say nothing: the rows made are measured
        // again.
        function remeasure() {
            let widest = 0;
            for (let i = 0; i < count; ++i) {
                widest = Math.max(widest, itemAtIndex(i)?.lineWidth ?? 0);
            }
            // One write: a zero in between would hide the bar, grow the list
            // and make rows while contentWidth is being worked out.
            longestSeen = Math.ceil(widest);
        }
        // The always-on vertical bar lies over the right edge.
        contentWidth: root.wrap ? width : Math.max(width, longestSeen + ScrollBar.vertical.width)
        flickableDirection: root.wrap ? Flickable.VerticalFlick : Flickable.HorizontalAndVerticalFlick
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

        function scrollSideways(dx) {
            contentX = Math.max(originX, Math.min(originX + contentWidth - width, contentX + dx));
        }

        // Shift turns the wheel sideways; macOS has done it already (the delta
        // comes in x), the other platforms have not.
        WheelHandler {
            enabled: !root.wrap
            acceptedModifiers: Qt.ShiftModifier
            target: null
            onWheel: event => {
                const pixels = event.pixelDelta.y || event.pixelDelta.x;
                const angle = event.angleDelta.y || event.angleDelta.x;
                list.scrollSideways(-(pixels || angle / 120 * 3 * lineMetrics.lineSpacing));
            }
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
            case Qt.Key_Left:
            case Qt.Key_Right:
                if (root.wrap) {
                    return;
                }
                scrollSideways((event.key === Qt.Key_Left ? -3 : 3) * lineMetrics.lineSpacing);
                break;
            case Qt.Key_PageUp:
                scrollBy(-height);
                break;
            case Qt.Key_PageDown:
                scrollBy(height);
                break;
            case Qt.Key_Home:
                positionViewAtBeginning();
                root.following = isAtEnd();
                break;
            case Qt.Key_End:
                root.following = true;
                toEnd();
                break;
            default:
                return;
            }
            event.accepted = true;
        }

        FontMetrics {
            id: lineMetrics

            font: Roost.theme.terminalFont
            // Queued: the rows take the new font first.
            onFontChanged: Qt.callLater(list.remeasure)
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
            if (root.following && !movingVertically && !ScrollBar.vertical.pressed) {
                toEnd();
            }
        }

        // The end by the rows themselves, not by the guesses the list makes
        // about those it has not made (wrapped rows are of many heights).
        // The first call makes the last rows; the view may then be pulled to
        // the guessed bound with no rows made for the new place, which a write
        // of contentY does; the last call goes by the rows now made.
        function toEnd() {
            positionViewAtEnd();
            if (count > 0) {
                contentY -= 1;
                positionViewAtEnd();
            }
        }

        function queuePin() {
            if (!pinQueued) {
                pinQueued = true;
                Qt.callLater(pin);
            }
        }

        // A sideways movement says nothing about the end.
        onMovingVerticallyChanged: {
            if (!movingVertically) {
                root.following = isAtEnd();
            }
        }
        // Wrapped rows get taller as the list gets narrower: the end moves.
        onContentHeightChanged: {
            if (root.following && root.wrap) {
                queuePin();
            }
        }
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

        // Outside the list (see its bottom margin).
        ScrollBar.horizontal: ScrollBar {
            id: sidewaysBar

            objectName: "logSidewaysBar"
            parent: root
            anchors.left: list.left
            anchors.right: list.right
            anchors.bottom: parent.bottom
            // Clear of the ring of the panel along its edge.
            anchors.bottomMargin: Roost.theme.cursorRingWidth + Roost.theme.spaceSmall
            visible: list.sideways
        }

        Connections {
            target: logModel

            // A reset is a new filter (or a restart of the ring): the newest
            // lines again.
            function onModelReset() {
                list.longestSeen = 0;
                list.contentX = list.originX;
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
            readonly property real lineWidth: line.implicitWidth

            width: ListView.view.width
            height: line.height

            ListView.onReused: list.noteWidth(line.implicitWidth)

            Text {
                id: line

                objectName: "logLine"
                // Wrapped, the line stops before the vertical bar (the room is
                // kept when there is no bar, or the height would depend on it).
                width: root.wrap ? parent.width - list.ScrollBar.vertical.width : implicitWidth
                wrapMode: root.wrap ? Text.Wrap : Text.NoWrap
                onImplicitWidthChanged: list.noteWidth(implicitWidth)
                Component.onCompleted: list.noteWidth(implicitWidth)
                font: Roost.theme.terminalFont
                color: root.levelColor(row.level)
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
        text: "To end"
        anchors.right: list.right
        anchors.bottom: list.bottom
        anchors.rightMargin: (list.ScrollBar.vertical ? list.ScrollBar.vertical.width : 0) + 8
        anchors.bottomMargin: Roost.theme.space
        visible: !root.following
        Accessible.name: "To end"
        onClicked: {
            root.following = true;
            list.toEnd();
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
}
