import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Roost.Api

// The command palette (design.md §16, "Палитра"), the popup of the field in the
// top strip of the window (CommandCenter.qml) and of the key of shell.palette.
// Plain text searches the sessions of the sessions list that the keyboard
// belongs to (LayoutView.listForSearch), as that list shows them and as its
// search does (the name the user gave, the state word, every word of the text
// is in the title, the state or the category; the sessions of its archive
// view); a text that starts with ">" lists the commands that the plugin
// manifests declare, with their keys and the marks of the keymap, and filters
// them by the rest. Where no list can open a session (the window has none, or
// the lists are hidden) the palette lists the commands only, whatever the
// text. The key opens it with ">" typed, the field with nothing. Up and Down
// move, Enter runs the command or opens the session, Escape or a press outside
// the card closes. The
// command runs through Roost.commands.runByPerson (a failure is shown in the
// strip) after the palette has closed, so that a command that opens a dialog
// or moves the focus (shell.reportBug, shell.focusList) does not start while
// the modal popup is still there; a session is opened by that list
// (SessionsPanel.openSession, what the command sessions.open runs) the same
// way: the command goes to the list that has the keyboard or that was the
// last, which with two lists is not the one of the terminal the person was in.
Popup {
    id: root

    // The model of the rows; a test reads it.
    readonly property alias commands: paletteModel
    // Commands that the window cannot run now, left out of the rows.
    property var hiddenCommands: []
    // The field of the top strip (CommandCenter.qml) that the palette opens
    // from: the card has its width and its place, and its own input lies over
    // it, same rect. Null: a centred card of 320.
    property Item anchorField: null
    // The rect of that field in the overlay: read again when the window or the
    // field moves or resizes (the listed properties are the dependencies).
    readonly property rect anchorRect: {
        if (anchorField === null || parent === null) {
            return Qt.rect(0, 0, 0, 0);
        }
        anchorField.x;
        anchorField.y;
        anchorField.width;
        anchorField.height;
        parent.width;
        parent.height;
        const at = anchorField.mapToItem(parent, 0, 0);
        return Qt.rect(Math.round(at.x), Math.round(at.y), Math.round(anchorField.width), Math.round(anchorField.height));
    }
    // The least the card is wide, whatever the field: rows are unreadable
    // below it; at that width the card is wider than the field, on its left
    // edge. A window too narrow for it makes the card narrower: the left edge
    // stays the field's, where the input row lies over the field.
    readonly property int leastWidth: 320
    // The height of the input row: that of the field.
    readonly property int inputHeight: anchorField !== null ? anchorRect.height : 40
    // The row that Enter would run.
    readonly property alias currentRow: list.currentIndex
    // The LayoutView of the window: the palette asks it for the list to search
    // and to open sessions in. Null: no list, the commands only.
    property var lists: null
    // The panel of that list, found when the popup opens (the keyboard is
    // still where the person had it) and found again when the layout changes
    // while it is open (`offeredPanel`), and null when no list can open a
    // session: the palette is then for the commands only.
    property var sessionPanel: null
    // The panel of the list that the layout offers now, read while the popup
    // is open: the lists may be hidden or replaced under it.
    readonly property var offeredPanel: {
        if (!visible || lists === null) {
            return null;
        }
        const list = lists.listForSearch();
        return list !== null ? list.panel : null;
    }
    // The command that runs when the popup has closed, with its args.
    property string pendingCommand: ""
    property var pendingArgs: undefined
    // What the field holds when the popup opens: ">" for the commands, "" for
    // the sessions.
    property string initialText: ""
    // The command of the chosen row (the key "agent/id" of a session): a
    // rebuild of the rows chooses it again.
    property string chosenCommand: ""
    // The rows are commands, not sessions: the text starts with ">", or there
    // is no list to open a session in.
    readonly property bool commandMode: sessionPanel === null || filterField.text.startsWith(">")
    // The sessions of the list, whatever the text.
    property int sessionsTotal: 0
    // The {agent, id} of each row of sessionModel.
    property var sessionRefs: []
    // The height of a palette row (design.md §18): 47, or the two lines of its
    // text and the paddings when the font is larger; the least the list may
    // have. Both lines may hold a label of the meta font (the key, "captures
    // input"). Measured with labels as the row's: a label rounds its line,
    // FontMetrics does not.
    readonly property real rowHeight: Math.max(47, Math.max(titleProbe.implicitHeight, keyProbe.implicitHeight) + Math.max(sourceProbe.implicitHeight, keyProbe.implicitHeight) + 1 + 8)
    Label {
        id: titleProbe

        visible: false
        font: root.demiBold(Roost.theme.rowFont)
        text: "M"
    }
    Label {
        id: keyProbe

        visible: false
        font: Roost.theme.metaFont
        text: "M"
    }
    Label {
        id: sourceProbe

        visible: false
        font: Roost.theme.smallFont
        text: "M"
    }
    // The card never gets higher than this: half of the window, but not below
    // the fixed parts and one row, and not above what the window leaves after
    // a margin on each side. Whole pixels: a half pixel blurs the hairline.
    readonly property real maxHeight: {
        // Summed from the parts, not taken from the content's implicit height:
        // that one holds the list's contentHeight, which depends on the height
        // of the list, which depends on this cap.
        const emptyLine = emptyLabel.visible ? emptyLabel.implicitHeight + emptyLabel.Layout.bottomMargin : 0;
        const fixedParts = topPadding + bottomPadding + header.Layout.topMargin + header.implicitHeight + filterField.Layout.preferredHeight + list.Layout.topMargin + list.Layout.bottomMargin + emptyLine + hairline.Layout.preferredHeight + footer.Layout.preferredHeight;
        const half = Math.max(Math.floor(parent.height / 2), fixedParts + rowHeight);
        return Math.max(0, Math.min(half, parent.height - y - Roost.theme.windowMargin));
    }

    // A font of the scale at the weight of the prototype's titles.
    function demiBold(base) {
        return Roost.theme.withWeight(base, Font.DemiBold);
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
    // to the text after ">" (all of it with no list); the sessions are rebuilt
    // here.
    function refilter() {
        // From the text, not from `commandMode`: a handler of the text may run
        // before the binding of the mode has.
        if (filterField.text.startsWith(">")) {
            paletteModel.filter = filterField.text.substring(1).replace(/^\s+/, "");
        } else if (sessionPanel === null) {
            paletteModel.filter = filterField.text.replace(/^\s+/, "");
        } else {
            paletteModel.filter = "";
            rebuildSessions();
        }
    }

    // The rows of the sessions that the list has for the text, as it shows
    // them (SessionsPanel.searchSessions): its title, its state word, its
    // search, its archive view. A session with no title shows its id. The
    // chosen session stays chosen when it is still there.
    // `keepView`: the rows are rebuilt because the sessions changed, not
    // because the text did, so the view stays where the person had put it.
    function rebuildSessions(keepView) {
        const scrolled = list.contentY;
        rebuilding = keepView === true;
        sessionModel.clear();
        sessionRefs = [];
        let total = 0;
        if (sessionPanel !== null) {
            const found = sessionPanel.searchSessions(filterField.text);
            const words = filterField.text.trim();
            total = words === "" ? found.length : sessionPanel.searchSessions("").length;
            for (const session of found) {
                // The roles of the rows are those of PaletteModel: the list
                // has one delegate. A session has its agent where a command
                // has its plugin, its folder where it has its id, its state
                // where it has its key.
                sessionRefs.push({
                    "agent": session.agent,
                    "id": session.id
                });
                sessionModel.append({
                    "commandId": session.cwd,
                    "title": session.title || session.id,
                    "plugin": session.agent,
                    "experimental": false,
                    "key": session.state,
                    "conflict": "",
                    "overridden": false,
                    "capturesInput": false,
                    "shadowed": ""
                });
            }
        }
        sessionsTotal = total;
        chooseRow();
        if (rebuilding) {
            // The same place, as far as the new rows reach.
            list.forceLayout();
            list.contentY = Math.max(list.originY, Math.min(scrolled, list.originY + list.contentHeight - list.height));
            rebuilding = false;
        }
    }

    // The rows of the sessions are being rebuilt with the view kept: the
    // chosen row is chosen again but is not scrolled to.
    property bool rebuilding: false

    // The layout changed while the popup is open: the list to search and to
    // open sessions in is found again. Where none can open a session now the
    // palette is for the commands, and Enter never goes to a list that is
    // hidden or gone.
    function followLayout() {
        const panel = offeredPanel;
        if (panel === sessionPanel) {
            return;
        }
        sessionPanel = panel;
        refilter();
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
        if (key === "" || (!commandMode && sessionPanel === null)) {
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
    // The card drops from the field of the top strip: its left edge, its top
    // and its width are the field's, and its input row (the first of the card)
    // lies over the field. As tall as its content (the rows of the list
    // included) up to maxHeight; the list scrolls when the rows do not fit.
    // The top is the field's, so typing, which changes the number of rows,
    // grows and shrinks the card downward only. With no field: a card of 320
    // at the top of the window. Never wider than the window less the margins
    // (with a field: less its left edge and a margin, so the input row never
    // leaves the field's place).
    width: anchorField !== null ? Math.max(0, Math.min(Math.max(leastWidth, anchorRect.width), parent.width - anchorRect.x - Roost.theme.windowMargin)) : Math.min(leastWidth, parent.width - 2 * Roost.theme.windowMargin)
    height: Math.round(Math.min(contentItem.implicitHeight + topPadding + bottomPadding, maxHeight))
    x: anchorField !== null ? anchorRect.x : Math.round((parent.width - width) / 2)
    y: anchorField !== null ? anchorRect.y : Roost.theme.windowMargin
    padding: 0
    // Modal, as a quick open: a press outside the card closes it, like Escape
    // (the keyboard goes back where it was), and the modal overlay takes that
    // press, so it does not act on what lies under it.
    modal: true
    Overlay.modal: Rectangle {
        color: Roost.theme.scrim
    }
    closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside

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
                radius: Roost.theme.radiusControl + (index + 1) * 3
                color: Roost.theme.shadow
                opacity: 0.025
            }
        }

        Rectangle {
            anchors.fill: parent
            // As the field it opens from: its corners lie inside the card's.
            radius: Roost.theme.radiusControl
            color: Roost.theme.surface
            border.width: 1
            border.color: Roost.theme.line
        }
    }

    onAboutToShow: {
        // Before anything is asked of the list: the keyboard is still where
        // the person had it.
        const list = lists !== null ? lists.listForSearch() : null;
        sessionPanel = list !== null ? list.panel : null;
        pendingCommand = "";
        pendingArgs = undefined;
        chosenCommand = "";
        filterField.text = initialText;
        filterField.cursorPosition = filterField.text.length;
        refilter();
    }
    onOfferedPanelChanged: {
        if (visible) {
            followLayout();
        }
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
        const list = sessionPanel;
        if (command === "sessions.open" && list !== null) {
            list.openSession(args);
        } else if (command !== "" && Roost.commands !== null) {
            Roost.commands.runByPerson(command, args);
        }
    }

    // The sessions come and go, and are renamed, while the palette is open:
    // the rows follow.
    Connections {
        function onSearchChanged() {
            root.sessionsChanged();
        }

        target: root.sessionPanel
    }

    function sessionsChanged() {
        if (visible && !commandMode) {
            rebuildSessions(true);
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
        hiddenCommands: root.hiddenCommands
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

        // The search field always has the focus while the palette is open, so
        // it always wears the ring.
        TextField {
            id: filterField

            objectName: "paletteField"
            Layout.fillWidth: true
            // The input row is the first of the card and as wide as it: it lies
            // over the field of the strip, same rect.
            Layout.preferredHeight: root.inputHeight
            leftPadding: 39 // grid-exception: 18-style.md, text after the icon of the field
            rightPadding: 12
            placeholderText: root.sessionPanel === null ? "Commands" : "Sessions, or > for commands"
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

            // Tabler Icons, icons/outline/search.svg (THIRD_PARTY_LICENSES).
            Icon {
                objectName: "paletteSearchIcon"
                x: 12
                anchors.verticalCenter: parent.verticalCenter
                color: Roost.theme.textMuted
                paths: '<path d="M3 10a7 7 0 1 0 14 0a7 7 0 1 0 -14 0"/><path d="M21 21l-6 -6"/>'
            }
        }

        // The header, under the input row: the title, and the line that says
        // where the keys go.
        ColumnLayout {
            id: header

            Layout.fillWidth: true
            Layout.fillHeight: false
            Layout.topMargin: 12
            Layout.leftMargin: 20
            Layout.rightMargin: 20
            spacing: Roost.theme.spaceSmall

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
                spacing: Roost.theme.space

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
            Layout.topMargin: Roost.theme.space
            Layout.bottomMargin: Roost.theme.space
            Layout.leftMargin: Roost.theme.panelPadding
            Layout.rightMargin: Roost.theme.panelPadding
            clip: true
            model: root.commandMode ? paletteModel : sessionModel
            currentIndex: -1
            boundsBehavior: Flickable.StopAtBounds
            ScrollBar.vertical: ScrollBar {}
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
                    // Keep the row that Enter would run on the screen, unless
                    // the rows were rebuilt under a view the person scrolled.
                    if (!root.rebuilding) {
                        positionViewAtIndex(currentIndex, ListView.Contain);
                    }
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
                required property bool experimental
                required property string key
                required property string conflict
                required property bool overridden
                required property bool capturesInput
                required property string shadowed

                objectName: "paletteRow"
                width: ListView.view.width
                implicitHeight: Math.max(root.rowHeight, contentItem.implicitHeight + topPadding + bottomPadding)
                topPadding: Roost.theme.spaceSmall
                bottomPadding: Roost.theme.spaceSmall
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
                        spacing: Roost.theme.space

                        Label {
                            objectName: "paletteTitle"
                            Layout.fillWidth: true
                            elide: Text.ElideRight
                            font: root.demiBold(Roost.theme.rowFont)
                            color: Roost.theme.text
                            textFormat: Text.PlainText
                            text: row.title
                        }

                        // The key takes at most 45% of the row, the rest is the
                        // title's; a long key is cut on the right.
                        Label {
                            objectName: "paletteKey"
                            Layout.maximumWidth: Math.floor(row.availableWidth * 0.45)
                            elide: Text.ElideRight
                            font: Roost.theme.metaFont
                            color: Roost.theme.textSecondary
                            textFormat: Text.PlainText
                            text: row.key
                        }
                    }

                    // The second line: where the command comes from, then the
                    // marks of its key. The marks do not elide; the id does.
                    RowLayout {
                        Layout.fillWidth: true
                        spacing: Roost.theme.space

                        // As the meta line of the head of the terminal ("state ·
                        // cwd", 06-panels.md): a folder is cut in the middle,
                        // for the end of a path says more; a command's id,
                        // on the right.
                        Label {
                            objectName: "paletteSource"
                            Layout.fillWidth: true
                            elide: root.commandMode ? Text.ElideRight : Text.ElideMiddle
                            font: Roost.theme.smallFont
                            color: Roost.theme.textMuted
                            textFormat: Text.PlainText
                            text: row.plugin + (row.experimental ? " · experimental" : "") + " · " + row.commandId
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
                            font: Roost.theme.metaFont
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
                        font: Roost.theme.metaFont
                        color: Roost.theme.warning
                        text: row.conflict
                    }

                    Label {
                        objectName: "paletteShadowed"
                        width: row.availableWidth
                        Layout.fillWidth: true
                        visible: row.shadowed !== ""
                        wrapMode: Text.Wrap
                        font: Roost.theme.metaFont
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
            Layout.bottomMargin: Roost.theme.space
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
            Layout.preferredHeight: Math.max(56, footerKeys.implicitHeight + footerBack.implicitHeight + 3 * spacing)
            Layout.leftMargin: 20
            Layout.rightMargin: 20
            spacing: Roost.theme.spaceSmall

            Item {
                Layout.fillHeight: true
            }

            Label {
                id: footerKeys

                objectName: "paletteFooterKeys"
                font: Roost.theme.metaFont
                color: Roost.theme.textSecondary
                text: root.commandMode ? "↑↓ select · Enter run" : "↑↓ select · Enter open"
            }

            Label {
                id: footerBack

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
