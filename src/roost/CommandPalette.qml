import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Roost.Api

// The command palette (design.md §16, "Палитра"), the popup of the field in the
// top strip of the window (CommandCenter.qml) and of the key of shell.palette.
// Plain text searches the sessions (Roost.sessions, as the search of the
// sessions list does: every word of the text is in the title, the folder or
// the state); a text that starts with ">" lists the commands that the plugin
// manifests declare, with their keys and the marks of the keymap, and filters
// them by the rest. The key opens it with ">" typed, the field with nothing.
// Up and Down move, Enter runs the command or opens the session, Escape
// closes. The command runs through Roost.commands.runByPerson (a failure is
// shown in the strip) after the palette has closed, so that a command that
// opens a dialog or moves the focus (shell.reportBug, shell.focusList) does
// not start while the modal popup is still there; a session is opened by the
// command sessions.open the same way.
Popup {
    id: root

    // The model of the rows; a test reads it.
    readonly property alias commands: paletteModel
    // The row that Enter would run.
    readonly property alias currentRow: list.currentIndex
    // The command that runs when the popup has closed, with its args.
    property string pendingCommand: ""
    property var pendingArgs: undefined
    // What the field holds when the popup opens: ">" for the commands, "" for
    // the sessions.
    property string initialText: ""
    // The command of the chosen row (the key "agent/id" of a session): a
    // rebuild of the rows chooses it again.
    property string chosenCommand: ""
    // The text starts with ">": the rows are commands, not sessions.
    readonly property bool commandMode: filterField.text.startsWith(">")
    // The sessions that Roost.sessions lists, whatever the text.
    property int sessionsTotal: 0
    // The {agent, id} of each row of sessionModel.
    property var sessionRefs: []
    // The height of a palette row (design.md §18): the least the list may have.
    readonly property int rowHeight: 47
    // The card never gets higher than this: half of the window, but not below
    // the fixed parts and one row, and not above what the window leaves after
    // a margin on each side. Whole pixels: a half pixel blurs the hairline.
    readonly property real maxHeight: {
        // Summed from the parts, not taken from the content's implicit height:
        // that one holds the list's contentHeight, which depends on the height
        // of the list, which depends on this cap.
        const emptyLine = emptyLabel.visible ? emptyLabel.implicitHeight + emptyLabel.Layout.bottomMargin : 0;
        const fixedParts = topPadding + bottomPadding + header.Layout.topMargin + header.implicitHeight + filterField.Layout.topMargin + filterField.Layout.preferredHeight + list.Layout.topMargin + list.Layout.bottomMargin + emptyLine + hairline.Layout.preferredHeight + footer.Layout.preferredHeight;
        const half = Math.max(Math.floor(parent.height / 2), fixedParts + rowHeight);
        return Math.max(0, Math.min(half, parent.height - 2 * Roost.theme.windowMargin));
    }

    // A font of the scale at the weight of the prototype's titles.
    function demiBold(base) {
        const font = base;
        font.weight = Font.DemiBold;
        return font;
    }

    // The key of the row: the id of a command, "agent/id" of a session.
    function rowKey(row) {
        if (row < 0) {
            return "";
        }
        if (commandMode) {
            return paletteModel.commandAt(row);
        }
        return row < sessionRefs.length ? sessionRefs[row].agent + "/" + sessionRefs[row].id : "";
    }

    // The rows for the text: the commands are the model's, with the filter set
    // to the text after ">"; the sessions are rebuilt here.
    function refilter() {
        // From the text, not from `commandMode`: a handler of the text may run
        // before the binding of the mode has.
        if (filterField.text.startsWith(">")) {
            paletteModel.filter = filterField.text.substring(1).replace(/^\s+/, "");
        } else {
            paletteModel.filter = "";
            rebuildSessions();
        }
    }

    // The rows of the sessions that have every word of the text (lower-cased)
    // in "title folder state". A session with no title shows its id. The
    // chosen session stays chosen when it is still there. Roost.sessions is
    // read by its roles as SessionsPanel.qml does: agent, id, title, cwd,
    // state, from Qt.UserRole.
    function rebuildSessions() {
        sessionModel.clear();
        sessionRefs = [];
        const words = filterField.text.toLowerCase().split(/\s+/).filter(word => word !== "");
        let total = 0;
        if (Roost.sessions !== null) {
            const count = Roost.sessions.rowCount();
            total = count;
            for (let row = 0; row < count; ++row) {
                const at = Roost.sessions.index(row, 0);
                const id = Roost.sessions.data(at, Qt.UserRole + 1) ?? "";
                const title = Roost.sessions.data(at, Qt.UserRole + 2) || id;
                const cwd = Roost.sessions.data(at, Qt.UserRole + 3) ?? "";
                const state = Roost.sessions.data(at, Qt.UserRole + 4) ?? "";
                const haystack = (title + " " + cwd + " " + state).toLowerCase();
                if (!words.every(word => haystack.indexOf(word) >= 0)) {
                    continue;
                }
                // The roles of the rows are those of PaletteModel: the list
                // has one delegate. A session has its agent where a command
                // has its plugin, its folder where it has its id, its state
                // where it has its key.
                const agent = Roost.sessions.data(at, Qt.UserRole) ?? "";
                sessionRefs.push({
                    "agent": agent,
                    "id": id
                });
                sessionModel.append({
                    "commandId": cwd,
                    "title": title,
                    "plugin": agent,
                    "key": state,
                    "conflict": "",
                    "overridden": false,
                    "capturesInput": false,
                    "shadowed": ""
                });
            }
        }
        sessionsTotal = total;
        chooseRow();
    }

    // Chooses the row of the chosen key again, else the first.
    function chooseRow() {
        let row = -1;
        for (let i = 0; i < list.count; ++i) {
            if (rowKey(i) === chosenCommand) {
                row = i;
                break;
            }
        }
        list.currentIndex = row >= 0 ? row : (list.count > 0 ? 0 : -1);
    }

    // Runs the command of the current row, or opens the session of it, and
    // closes the palette.
    function accept() {
        const key = rowKey(list.currentIndex);
        if (key === "") {
            return;
        }
        if (commandMode) {
            pendingCommand = key;
            pendingArgs = undefined;
        } else {
            pendingCommand = "sessions.open";
            pendingArgs = sessionRefs[list.currentIndex];
        }
        close();
    }

    objectName: "commandPalette"
    parent: Overlay.overlay
    // The card of the prototype's side view (design.md §18): 304
    // wide, as tall as its content (the rows of the list included) up to
    // maxHeight; the list scrolls when the rows do not fit. The top is where a
    // card of maxHeight would have it centred, so typing, which changes the
    // number of rows, grows and shrinks the card downward only and the header
    // and the field stay put.
    width: Math.min(304, parent.width - 2 * Roost.theme.windowMargin)
    height: Math.round(Math.min(contentItem.implicitHeight + topPadding + bottomPadding, maxHeight))
    x: Math.round((parent.width - width) / 2)
    y: Math.round((parent.height - maxHeight) / 2)
    padding: 0
    modal: true
    closePolicy: Popup.CloseOnEscape

    // A card: the surface, the hairline, and a soft shadow made of a few
    // translucent rounded rectangles behind it (no effect, no dependency).
    background: Item {
        Repeater {
            model: 4

            Rectangle {
                required property int index

                anchors.fill: parent
                anchors.margins: -(index + 1) * 3
                anchors.topMargin: -(index + 1) * 3 + 6
                anchors.bottomMargin: -(index + 1) * 3 - 6
                radius: Roost.theme.radiusCard + (index + 1) * 3
                color: Roost.theme.text
                opacity: 0.025
            }
        }

        Rectangle {
            anchors.fill: parent
            radius: Roost.theme.radiusCard
            color: Roost.theme.surface
            border.width: 1
            border.color: Roost.theme.line
        }
    }

    onAboutToShow: {
        pendingCommand = "";
        pendingArgs = undefined;
        chosenCommand = "";
        filterField.text = initialText;
        filterField.cursorPosition = filterField.text.length;
        refilter();
    }
    onCommandModeChanged: {
        if (visible) {
            refilter();
        }
    }
    onOpened: filterField.forceActiveFocus()
    onClosed: {
        const command = pendingCommand;
        const args = pendingArgs;
        pendingCommand = "";
        pendingArgs = undefined;
        if (command !== "" && Roost.commands !== null) {
            Roost.commands.runByPerson(command, args);
        }
    }

    // The sessions come and go while the palette is open: the rows follow.
    Connections {
        function onRowsInserted() {
            root.sessionsChanged();
        }

        function onRowsRemoved() {
            root.sessionsChanged();
        }

        function onModelReset() {
            root.sessionsChanged();
        }

        function onDataChanged() {
            root.sessionsChanged();
        }

        target: Roost.sessions
    }

    function sessionsChanged() {
        if (visible && !commandMode) {
            rebuildSessions();
        }
    }

    // The rows of the sessions, with the roles of PaletteModel.
    ListModel {
        id: sessionModel

        objectName: "paletteSessions"
    }

    PaletteModel {
        id: paletteModel

        objectName: "paletteModel"
        onFilterChanged: list.currentIndex = rowCount() > 0 ? 0 : -1
        onRebuilt: {
            if (root.commandMode) {
                const row = rowOf(root.chosenCommand);
                list.currentIndex = row >= 0 ? row : (rowCount() > 0 ? 0 : -1);
            }
        }
    }

    contentItem: ColumnLayout {
        spacing: 0

        // The header: the title, and the line that says where the keys go.
        ColumnLayout {
            id: header

            Layout.fillWidth: true
            Layout.fillHeight: false
            Layout.topMargin: 17
            Layout.leftMargin: 20
            Layout.rightMargin: 20
            spacing: 5

            Label {
                objectName: "paletteHeading"
                Layout.fillWidth: true
                elide: Text.ElideRight
                font: Roost.theme.titleFont
                color: Roost.theme.text
                text: root.commandMode ? "Commands" : "Sessions"
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: 6

                Rectangle {
                    implicitWidth: 8
                    implicitHeight: 8
                    radius: 4
                    color: Roost.theme.focus
                }

                Label {
                    objectName: "paletteHint"
                    Layout.fillWidth: true
                    elide: Text.ElideRight
                    font: root.demiBold(Roost.theme.metaFont)
                    color: Roost.theme.focus
                    text: (root.commandMode ? "Input in commands" : "Input in sessions") + " · Esc to close"
                }
            }
        }

        // The search field always has the focus while the palette is open, so
        // it always wears the ring.
        TextField {
            id: filterField

            objectName: "paletteField"
            Layout.fillWidth: true
            Layout.topMargin: 6
            Layout.leftMargin: Roost.theme.panelPadding
            Layout.rightMargin: Roost.theme.panelPadding
            Layout.preferredHeight: 40
            leftPadding: 39
            rightPadding: 12
            placeholderText: "Sessions, or > for commands"
            placeholderTextColor: Roost.theme.textMuted
            color: Roost.theme.text
            onTextChanged: {
                if (root.visible) {
                    root.refilter();
                }
            }
            Keys.onUpPressed: list.currentIndex = Math.max(0, list.currentIndex - 1)
            Keys.onDownPressed: list.currentIndex = Math.min(list.count - 1, list.currentIndex + 1)
            Keys.onReturnPressed: root.accept()
            Keys.onEnterPressed: root.accept()

            background: Rectangle {
                radius: Roost.theme.radiusControl
                color: Roost.theme.inputBackground
                border.width: Roost.theme.cursorRingWidth
                border.color: Roost.theme.focus
            }

            Label {
                objectName: "paletteSearchIcon"
                x: 13
                anchors.verticalCenter: parent.verticalCenter
                font: Roost.theme.headingFont
                color: Roost.theme.textMuted
                text: "⌕"
            }
        }

        ListView {
            id: list

            objectName: "paletteList"
            Layout.fillWidth: true
            Layout.fillHeight: true
            // As tall as the rows; the card caps the height, and the layout
            // takes the rest from this list first.
            Layout.preferredHeight: contentHeight
            // One row at least, so a small window does not take the chosen
            // row away.
            Layout.minimumHeight: Math.min(root.rowHeight, contentHeight)
            Layout.topMargin: 8
            Layout.bottomMargin: 8
            Layout.leftMargin: Roost.theme.panelPadding
            Layout.rightMargin: Roost.theme.panelPadding
            clip: true
            model: root.commandMode ? paletteModel : sessionModel
            currentIndex: -1
            boundsBehavior: Flickable.StopAtBounds
            // No delegates are made ahead of the view: one that is still being
            // made when the filter shrinks the list is cancelled with a Qt warning.
            cacheBuffer: 0
            // A smaller window shortens the list: the chosen row stays on it.
            onHeightChanged: {
                if (currentIndex >= 0) {
                    positionViewAtIndex(currentIndex, ListView.Contain);
                }
            }
            onCurrentIndexChanged: {
                if (currentIndex >= 0) {
                    // Keep the row that Enter would run on the screen.
                    positionViewAtIndex(currentIndex, ListView.Contain);
                    root.chosenCommand = root.rowKey(currentIndex);
                }
            }
            // The other kind of rows: the first one is chosen.
            onModelChanged: currentIndex = count > 0 ? 0 : -1

            // The model has no groups (a command belongs to a plugin, and the
            // palette lists them in one run), so there are no group headings.
            delegate: ItemDelegate {
                id: row

                required property int index
                required property string commandId
                required property string title
                required property string plugin
                required property string key
                required property string conflict
                required property bool overridden
                required property bool capturesInput
                required property string shadowed

                objectName: "paletteRow"
                width: ListView.view.width
                implicitHeight: Math.max(root.rowHeight, contentItem.implicitHeight + topPadding + bottomPadding)
                topPadding: 4
                bottomPadding: 4
                leftPadding: 12
                rightPadding: 12
                highlighted: ListView.isCurrentItem
                onClicked: {
                    list.currentIndex = row.index;
                    root.accept();
                }

                background: Rectangle {
                    radius: Roost.theme.radiusControl
                    color: row.highlighted ? Roost.theme.selectedBackground : (row.hovered ? Roost.theme.hoverBackground : "transparent")
                }

                contentItem: ColumnLayout {
                    spacing: 1

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 8

                        Label {
                            objectName: "paletteTitle"
                            Layout.fillWidth: true
                            elide: Text.ElideRight
                            font: root.demiBold(Roost.theme.rowFont)
                            color: Roost.theme.text
                            text: row.title
                        }

                        // The key takes at most 45% of the row, the rest is the
                        // title's; a long key is cut on the right.
                        Label {
                            objectName: "paletteKey"
                            Layout.maximumWidth: Math.floor(row.availableWidth * 0.45)
                            elide: Text.ElideRight
                            font: Roost.theme.smallFont
                            color: Roost.theme.textSecondary
                            text: row.key
                        }
                    }

                    // The second line: where the command comes from, then the
                    // marks of its key. The marks do not elide; the id does.
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: 8

                        Label {
                            Layout.fillWidth: true
                            elide: Text.ElideRight
                            font: Roost.theme.smallFont
                            color: Roost.theme.textMuted
                            text: row.plugin + " · " + row.commandId
                        }

                        Label {
                            objectName: "paletteOverridden"
                            visible: row.overridden
                            font: Roost.theme.smallFont
                            color: Roost.theme.accent
                            text: "keymap.json"
                        }

                        Label {
                            objectName: "paletteCaptures"
                            visible: row.capturesInput
                            font: Roost.theme.smallFont
                            color: Roost.theme.warning
                            text: "captures input"
                        }
                    }

                    Label {
                        objectName: "paletteConflict"
                        // The width is known when the row is made, so the
                        // wrapped height is too: the list measures its rows
                        // once, and a row that grows after it was placed
                        // leaves the chosen one out of view.
                        width: row.availableWidth
                        Layout.fillWidth: true
                        visible: row.conflict !== ""
                        wrapMode: Text.Wrap
                        font: Roost.theme.smallFont
                        color: Roost.theme.warning
                        text: row.conflict
                    }

                    Label {
                        objectName: "paletteShadowed"
                        width: row.availableWidth
                        Layout.fillWidth: true
                        visible: row.shadowed !== ""
                        wrapMode: Text.Wrap
                        font: Roost.theme.smallFont
                        color: Roost.theme.warning
                        text: row.shadowed
                    }
                }
            }
        }

        Label {
            id: emptyLabel

            objectName: "paletteEmpty"
            Layout.leftMargin: Roost.theme.panelPadding + 12
            Layout.bottomMargin: 8
            visible: list.count === 0
            font: Roost.theme.metaFont
            color: Roost.theme.textMuted
            text: root.commandMode ? (paletteModel.total === 0 ? "No commands." : "No command matches.") : (root.sessionsTotal === 0 ? "No sessions." : "No session matches.")
        }

        // The footer: a hairline, and what the keys do.
        Rectangle {
            id: hairline

            Layout.fillWidth: true
            Layout.preferredHeight: 1
            color: Roost.theme.line
        }

        ColumnLayout {
            id: footer

            Layout.fillWidth: true
            Layout.fillHeight: false
            Layout.preferredHeight: 56
            Layout.leftMargin: 20
            Layout.rightMargin: 20
            spacing: 4

            Item {
                Layout.fillHeight: true
            }

            Label {
                objectName: "paletteFooterKeys"
                font: Roost.theme.metaFont
                color: Roost.theme.textSecondary
                text: root.commandMode ? "↑↓ select · Enter run" : "↑↓ select · Enter open"
            }

            Label {
                objectName: "paletteFooterBack"
                font: Roost.theme.metaFont
                color: Roost.theme.textSecondary
                text: "Esc back"
            }

            Item {
                Layout.fillHeight: true
            }
        }
    }
}
