import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Roost.Api

// The settings page of the notifications plugin (contributes.settings,
// design.md §5): the events that notify at all, how they notify (three
// checkboxes, any combination: the banner of the desktop, the sound, the
// commands of the user) and the commands that run for them, each with its
// events, a switch, a Test button and the outcome of its last run. The list of
// the commands and "Add command" show only while "Custom commands" is checked.
// The settings window shows it as the category "Notifications".
//
// The page reads and writes the document of its plugin: `settings` is the
// user's (written here, read by the backend), `results` is the backend's
// (read here). Every change is one store.patch of the one key that changed; a
// change of the commands patches the whole `commands` array, because a patch
// (RFC 7386) replaces an array. A text is written when its editing finishes
// (Enter, or the focus leaving the field), not at each key. The page follows
// store.changed, the results of the backend and a second writer among them,
// and does not touch a field whose text the user has changed and not yet
// finished.
//
// Under the help of the commands: "What can I use?" unfolds the list of the
// variables a command is given (the contract of design.md §5,
// ROOST_NOTIFY_VERSION=1: `variables` below lists the names that
// Notifier::MakeJob sets, and a test compares the two). The field of a command
// shows the banner of the platform while it is empty.
//
// A row is its command, not its place: a document is matched to the rows by
// the name of the command, so that a row keeps its state (the text being
// typed, the last Test, "Show all") when another writer adds or removes other
// commands. A command is written as the object the document had, with the four
// fields of the page set over it, so that what the page does not know survives.
Item {
    id: root

    // Set by the window before Component.onCompleted.
    property string pluginId
    // The `results` of the document: {<command name>: {exitCode?, error?,
    // stderr, at, event}}.
    property var results: ({})
    // Writes sent whose answer is not here yet. The document of a window that
    // is read meanwhile can be older than the last write: it is read again
    // when the last answer is in.
    property int writing: 0
    // Counts the resets of `writing` (see writeWatchdog): an answer that comes
    // after its write was given up on is not counted again.
    property int writeEpoch: 0
    // The id of the next row; a row keeps it as long as the page lives.
    property int nextRowId: 1
    // The commands as the document last had them, by row id: the page writes a
    // command as its original with its own fields over it.
    property var originals: ({})
    // The items of the `commands` array of the document, in its order: {key:
    // row id} for a command, {raw: value} for an item that is no object (kept
    // in place, the page has no row for it).
    property var order: []
    // The command that "Remove" took out last, for the line with Undo: {row:
    // its fields, index: its place among the rows, place: its place in
    // `order` (-1 when it was not in the document), original: its object in
    // the document}. Null when there is nothing to give back: the next change
    // of the page or the closing of the window ends it.
    property var removed: null
    // The line with Undo that is shown, to bring it into view.
    property Item undoItem: null
    // The line is new, and is to be brought into view when it is laid out.
    property bool undoReveal: false
    // The `commands` that the page wrote last, as canonical(): a document with
    // other commands is a change that another writer made, and it ends the
    // offer to give a command back (Undo would write over it).
    property string writtenCommands: ""

    // What the backend takes for a missing field (backend/settings.hpp): the
    // banner on, the sound off, the commands on, the events blocked and failed,
    // no commands. A command without `events` runs for every event, the page
    // shows it so.
    readonly property bool defaultDesktop: true
    readonly property bool defaultSound: false
    readonly property bool defaultCustom: true
    readonly property var defaultEvents: ["blocked", "failed"]
    readonly property var eventNames: ["blocked", "done", "failed"]
    readonly property var eventTitles: ({
            "blocked": "Needs you",
            "done": "Done",
            "failed": "Failed"
        })
    // How many lines of the stderr of a command the row shows before "Show
    // all".
    readonly property int stderrLines: 3

    implicitHeight: column.implicitHeight

    function isObject(value) {
        return value !== null && typeof value === "object" && !Array.isArray(value);
    }

    // The names of the events of a stored array that are known, in the order of
    // eventNames; null when the value is no array.
    function knownEvents(value) {
        if (!Array.isArray(value)) {
            return null;
        }
        return eventNames.filter(name => value.includes(name));
    }

    // One command of the document as a row of the list: the events of the
    // command as three flags.
    function rowOf(command) {
        const events = knownEvents(command.events) ?? eventNames;
        return {
            "name": nameOf(command),
            "run": typeof command.run === "string" ? command.run : "",
            "blocked": events.includes("blocked"),
            "done": events.includes("done"),
            "failed": events.includes("failed"),
            "isEnabled": typeof command.enabled === "boolean" ? command.enabled : true,
            "saved": true
        };
    }

    // The value as text with the keys of every object in order: the document
    // that roostd gives back need not have the keys in the order they were
    // written in.
    function canonical(value) {
        if (Array.isArray(value)) {
            return "[" + value.map(canonical).join(",") + "]";
        }
        if (isObject(value)) {
            return "{" + Object.keys(value).sort().map(key => JSON.stringify(key) + ":" + canonical(value[key])).join(",") + "}";
        }
        return JSON.stringify(value) ?? "null";
    }

    function nameOf(command) {
        return typeof command.name === "string" ? command.name : "";
    }

    // The variables of the contract of a command (design.md §5): the name,
    // what it holds and a sample. The same names as Notifier::MakeJob sets.
    readonly property var variables: [
        {
            "name": "ROOST_MESSAGE",
            "help": "the text to show a person",
            "sample": "My session needs you"
        },
        {
            "name": "ROOST_DETAIL",
            "help": "the longer text the agent gave for the event; empty if it gave none",
            "sample": "Allow Bash: rm -rf build?"
        },
        {
            "name": "ROOST_SESSION_TITLE",
            "help": "the title of the session",
            "sample": "My session"
        },
        {
            "name": "ROOST_EVENT",
            "help": "what happened: blocked, done, failed, or test for the Test button",
            "sample": "blocked"
        },
        {
            "name": "ROOST_STATE",
            "help": "the state of the session",
            "sample": "blocked"
        },
        {
            "name": "ROOST_SESSION_CWD",
            "help": "the folder the session works in",
            "sample": "/Users/me/project"
        },
        {
            "name": "ROOST_AGENT",
            "help": "the agent of the session",
            "sample": "claude"
        },
        {
            "name": "ROOST_SESSION_ID",
            "help": "the id of the session",
            "sample": "3f2a9c1e"
        },
        {
            "name": "ROOST_NOTIFY_VERSION",
            "help": "the version of this list; it changes only when a value changes its meaning",
            "sample": "1"
        }
    ]
    readonly property bool onMac: Qt.platform.os === "osx"
    // What the field of a command shows while it is empty: the banner of the
    // platform.
    readonly property string placeholderCommand: onMac ? "osascript -e 'on run argv' -e 'display notification (item 1 of argv) with title (item 2 of argv)' -e 'end run' \"$ROOST_MESSAGE\" \"$ROOST_SESSION_TITLE\"" : "notify-send -- \"$ROOST_MESSAGE\""
    // The width of the column of the names: the widest name in its font, so
    // that it follows the size of the font.
    readonly property real variableNameWidth: {
        void nameFont.font;
        return Math.ceil(Math.max(...variables.map(item => nameFont.advanceWidth(item.name))));
    }
    property bool variablesOpen: false

    // The command of the row at `index` as the document keeps it: the object it
    // had, the four fields of the page set over it. The events the page does
    // not know stay behind the three it toggles.
    function commandOf(index) {
        const row = rows.get(index);
        const original = originals[row.rowId] ?? {};
        const unknown = Array.isArray(original.events) ? original.events.filter(name => !eventNames.includes(name)) : [];
        return Object.assign({}, original, {
            "name": row.name,
            "run": row.run,
            "events": eventNames.filter(name => row[name]).concat(unknown),
            "enabled": row.isEnabled
        });
    }

    function indexOfRow(rowId) {
        for (let i = 0; i < rows.count; ++i) {
            if (rows.get(i).rowId === rowId) {
                return i;
            }
        }
        return -1;
    }

    function eventsOfSwitches() {
        return eventNames.filter(name => eventSwitches.itemAt(eventNames.indexOf(name)).checked);
    }

    // Shows the document: the switches and boxes, the results and the rows. A field that
    // has the keyboard keeps its text (the delegate decides).
    function showDocument(document) {
        const settings = isObject(document?.settings) ? document.settings : {};
        bannerBox.checked = typeof settings.desktop === "boolean" ? settings.desktop : defaultDesktop;
        soundBox.checked = typeof settings.sound === "boolean" ? settings.sound : defaultSound;
        customBox.checked = typeof settings.custom === "boolean" ? settings.custom : defaultCustom;
        const events = knownEvents(settings.events) ?? defaultEvents;
        for (let i = 0; i < eventNames.length; ++i) {
            eventSwitches.itemAt(i).checked = events.includes(eventNames[i]);
        }
        results = isObject(document?.results) ? document.results : ({});
        showCommands(Array.isArray(settings.commands) ? settings.commands : []);
    }

    // The rows follow the `commands` array: a command of the document goes to
    // the row of the same name (a saved one), a new name makes a row, a name
    // that is gone takes its row away. The rows that are not saved yet stay,
    // after the others.
    function showCommands(items) {
        if (removed !== null && canonical(items) !== writtenCommands) {
            removed = null;
        }
        const taken = {};
        const matches = items.map(item => {
            if (!isObject(item)) {
                return -1;
            }
            for (let i = 0; i < rows.count; ++i) {
                const row = rows.get(i);
                if (row.saved && !taken[row.rowId] && row.name === nameOf(item)) {
                    taken[row.rowId] = true;
                    return row.rowId;
                }
            }
            return 0;
        });
        for (let i = rows.count - 1; i >= 0; --i) {
            const row = rows.get(i);
            if (row.saved && !taken[row.rowId]) {
                delete originals[row.rowId];
                rows.remove(i);
            }
        }
        const nextOrder = [];
        let place = 0;
        items.forEach((item, n) => {
            if (!isObject(item)) {
                nextOrder.push({
                    "raw": item
                });
                return;
            }
            const data = rowOf(item);
            let rowId = matches[n];
            if (rowId === 0) {
                rowId = nextRowId++;
                data.rowId = rowId;
                rows.insert(place, data);
            } else {
                const at = indexOfRow(rowId);
                if (at !== place) {
                    rows.move(at, place, 1);
                }
                for (const field in data) {
                    if (rows.get(place)[field] !== data[field]) {
                        rows.setProperty(place, field, data[field]);
                    }
                }
            }
            originals[rowId] = item;
            nextOrder.push({
                "key": rowId
            });
            ++place;
        });
        order = nextOrder;
    }

    function read() {
        Roost.store.get(pluginId, (error, result) => {
            if (!error && writing === 0) {
                showDocument(result.document);
            }
        });
    }

    // One patch of `settings`. The answer of the last write of a run of them
    // reads the document again.
    function write(settings) {
        // The next change of the page ends the offer to give a command back.
        removed = null;
        const epoch = writeEpoch;
        // A call that cannot be made (the page has no store to call) has no
        // answer to wait for.
        if (Roost.store.patch(pluginId, {
            "settings": settings
        }, error => {
            if (epoch !== writeEpoch) {
                return;
            }
            --writing;
            if (writing === 0) {
                writeWatchdog.stop();
                read();
            }
        }) === false) {
            return;
        }
        ++writing;
        writeWatchdog.restart();
    }

    // Writes the commands: the items of the document in their order (the
    // commands the page has no row for, the rows that are gone left out), then
    // the rows that are new and have a command. A row whose command is empty
    // and never was written is not a command yet.
    function writeCommands() {
        const value = [];
        const nextOrder = [];
        const written = {};
        for (const entry of order) {
            if (entry.key === undefined) {
                value.push(entry.raw);
                nextOrder.push(entry);
                continue;
            }
            const index = indexOfRow(entry.key);
            if (index >= 0) {
                value.push(commandOf(index));
                nextOrder.push(entry);
                written[entry.key] = true;
            }
        }
        for (let i = 0; i < rows.count; ++i) {
            const row = rows.get(i);
            if (!written[row.rowId] && !row.saved && row.run !== "") {
                value.push(commandOf(i));
                nextOrder.push({
                    "key": row.rowId
                });
                rows.setProperty(i, "saved", true);
            }
        }
        order = nextOrder;
        for (const entry of nextOrder) {
            if (entry.key !== undefined) {
                originals[entry.key] = value[nextOrder.indexOf(entry)];
            }
        }
        writtenCommands = canonical(value);
        write({
            "commands": value
        });
    }

    // Whether a change of the row at `index` is a change of the document: it
    // is for a command that is written, or one that has its command.
    function isWritten(index) {
        const row = rows.get(index);
        return row.saved || row.run !== "";
    }

    // The text of the problem with a name for the row at `index`, "" for none.
    function nameProblem(index, name) {
        if (name === "") {
            return "The name is empty.";
        }
        for (let i = 0; i < rows.count; ++i) {
            if (i !== index && rows.get(i).name === name) {
                return "A command named \"" + name + "\" exists already.";
            }
        }
        return "";
    }

    // "command 1", "command 2", ...: the first that is free.
    function freeName() {
        for (let n = 1; ; ++n) {
            const name = "command " + n;
            if (nameProblem(-1, name) === "") {
                return name;
            }
        }
    }

    // A new row is on the page only: it is written when it has a command.
    function addCommand() {
        removed = null;
        rows.append({
            "rowId": nextRowId++,
            "name": freeName(),
            "run": "",
            "blocked": true,
            "done": true,
            "failed": true,
            "isEnabled": true,
            "saved": false
        });
        commands.itemAt(rows.count - 1).focusName();
    }

    // Takes the row out. The keyboard goes to the name of the next row, of the
    // previous one for the last, to Add command for none: the control that had
    // it goes with the row.
    // A written command is offered back: the line under the list says it and
    // has Undo (design.md §19, "Опасные действия"); a row that holds nothing
    // yet has nothing to give back.
    function removeCommand(index) {
        const wasWritten = isWritten(index);
        let gone = null;
        if (wasWritten) {
            const row = rows.get(index);
            const place = order.findIndex(entry => entry.key === row.rowId);
            gone = {
                "row": {
                    "name": row.name,
                    "run": row.run,
                    "blocked": row.blocked,
                    "done": row.done,
                    "failed": row.failed,
                    "isEnabled": row.isEnabled,
                    "saved": row.saved
                },
                "index": index,
                "place": place,
                "original": place >= 0 ? originals[row.rowId] : undefined
            };
        }
        rows.remove(index);
        if (wasWritten) {
            writeCommands();
            removed = gone;
            // Once per removal, here and not from the line: the line is made
            // anew with its row, and would say it again.
            Accessible.announce("Command \"" + gone.row.name + "\" removed, Undo is available", Accessible.Polite);
            undoReveal = true;
        }
        const next = commands.itemAt(Math.min(index, rows.count - 1));
        if (next) {
            next.focusName();
        } else {
            addButton.forceActiveFocus(Qt.TabFocusReason);
        }
    }

    // The line with Undo in view of the window's scrolled form: the keyboard
    // goes to a neighbour of the removed row, and the line, the only way back,
    // may be below the visible part. The window follows the keyboard only.
    // At the first frame after the line was made, when the layout has put it.
    function revealUndo() {
        const line = undoItem;
        if (!undoReveal || !line || line.height <= 0) {
            return;
        }
        undoReveal = false;
        let flick = line;
        while (flick && flick.contentY === undefined) {
            flick = flick.parent;
        }
        if (!flick) {
            return;
        }
        const top = line.mapToItem(flick.contentItem, 0, 0).y;
        const bottom = top + line.height;
        if (top < flick.contentY) {
            flick.contentY = Math.max(0, top);
        } else if (bottom > flick.contentY + flick.height) {
            flick.contentY = Math.min(bottom - flick.height, flick.contentHeight - flick.height);
        }
    }

    // Puts the removed command back where it was, with the fields it had, and
    // writes it. The keyboard goes to its name.
    function undoRemove() {
        const gone = removed;
        removed = null;
        if (gone === null) {
            return;
        }
        const rowId = nextRowId++;
        const index = Math.min(gone.index, rows.count);
        rows.insert(index, Object.assign({
            "rowId": rowId
        }, gone.row));
        if (gone.original !== undefined) {
            originals[rowId] = gone.original;
            const next = order.slice();
            next.splice(Math.min(gone.place, next.length), 0, {
                "key": rowId
            });
            order = next;
        }
        writeCommands();
        commands.itemAt(index)?.focusName();
    }

    // The line of the last run of a command: "exit 0 · 12:03", "timeout ·
    // 12:03"; "" before the first run.
    function resultLine(result) {
        if (!isObject(result)) {
            return "";
        }
        const outcome = typeof result.error === "string" ? result.error : "exit " + result.exitCode;
        const at = typeof result.at === "number" ? Qt.formatTime(new Date(result.at), "hh:mm") : "";
        return at === "" ? outcome : outcome + " · " + at;
    }

    // The last lines of the stderr of a run, all of it when `all` is set.
    function stderrTail(result, all) {
        const text = isObject(result) && typeof result.stderr === "string" ? result.stderr.trim() : "";
        const lines = text === "" ? [] : text.split("\n");
        return all || lines.length <= stderrLines ? lines.join("\n") : "…\n" + lines.slice(-stderrLines).join("\n");
    }

    function stderrIsCut(result) {
        return stderrTail(result, true) !== stderrTail(result, false);
    }

    Component.onCompleted: read()

    // The controls of the page, in the light style (design.md §18).
    // The plugin does not import them from the shell: they follow the same
    // tokens and sizes as the controls of the settings window and of the
    // sessions panel.
    component PageSwitch: Switch {
        id: toggle

        implicitHeight: 38
        font: Roost.theme.uiFont
        spacing: 12

        // The track and the knob in the tokens: `primary` on, `textMuted` off
        // (the knob keeps its contrast).
        indicator: Rectangle {
            x: toggle.leftPadding
            y: (toggle.height - height) / 2
            implicitWidth: 40
            implicitHeight: 22
            radius: height / 2
            color: toggle.checked ? Roost.theme.primary : Roost.theme.textMuted

            // The ring of the focus around the track, outside with a gap of 2
            // px.
            Rectangle {
                anchors.fill: parent
                anchors.margins: -(2 + Roost.theme.cursorRingWidth)
                visible: toggle.visualFocus
                radius: height / 2
                color: "transparent"
                border.width: Roost.theme.cursorRingWidth
                border.color: Roost.theme.focus
            }

            Rectangle {
                x: toggle.checked ? parent.width - width - 2 : 2
                y: 2
                width: parent.height - 4
                height: width
                radius: width / 2
                color: Roost.theme.surface
            }
        }
        contentItem: Text {
            text: toggle.text
            font: toggle.font
            color: Roost.theme.text
            verticalAlignment: Text.AlignVCenter
            leftPadding: toggle.indicator.width + toggle.spacing
        }
        background: null
    }

    component PageCheckBox: CheckBox {
        id: box

        implicitHeight: 34
        font: Roost.theme.rowFont
        spacing: 8

        indicator: Rectangle {
            x: box.leftPadding
            y: (box.height - height) / 2
            implicitWidth: 20
            implicitHeight: 20
            radius: Roost.theme.radiusSmall
            color: box.checked ? Roost.theme.primary : Roost.theme.inputBackground
            border.width: 1
            border.color: box.checked ? color : Roost.theme.textMuted

            // Tabler Icons, icons/outline/check.svg (THIRD_PARTY_LICENSES).
            Icon {
                objectName: "checkMark"
                anchors.centerIn: parent
                visible: box.checked
                size: 14
                color: Roost.theme.primaryText
                paths: '<path d="M5 12l5 5l10 -10"/>'
            }

            Rectangle {
                anchors.fill: parent
                anchors.margins: -(2 + Roost.theme.cursorRingWidth)
                visible: box.visualFocus
                radius: Roost.theme.radiusSmall + 2 + Roost.theme.cursorRingWidth
                color: "transparent"
                border.width: Roost.theme.cursorRingWidth
                border.color: Roost.theme.focus
            }
        }
        contentItem: Text {
            text: box.text
            font: box.font
            color: Roost.theme.text
            verticalAlignment: Text.AlignVCenter
            leftPadding: box.indicator.width + box.spacing
        }
        background: null
    }

    component PageButton: Button {
        id: control

        implicitHeight: Math.max(34, implicitContentHeight + topPadding + bottomPadding)
        leftPadding: 12
        rightPadding: 12
        font: Roost.theme.rowFont

        Keys.onReturnPressed: {
            if (control.enabled) {
                control.clicked();
            }
        }
        Keys.onEnterPressed: {
            if (control.enabled) {
                control.clicked();
            }
        }

        contentItem: Text {
            text: control.text
            font: control.font
            elide: Text.ElideRight
            horizontalAlignment: Text.AlignHCenter
            verticalAlignment: Text.AlignVCenter
            color: !control.enabled ? Roost.theme.textMuted : control.hovered ? Roost.theme.text : Roost.theme.textSecondary
        }

        background: Rectangle {
            implicitWidth: 64
            radius: Roost.theme.radiusControl
            color: !control.enabled ? Roost.theme.controlBackground : (control.down ? Roost.theme.pressedBackground : control.hovered ? Roost.theme.hoverBackground : Roost.theme.surface)
            border.width: 1
            border.color: Roost.theme.line

            // The ring of the focus, outside with a gap of 2 px.
            Rectangle {
                anchors.fill: parent
                anchors.margins: -(2 + Roost.theme.cursorRingWidth)
                visible: control.visualFocus
                radius: Roost.theme.radiusControl + 2 + Roost.theme.cursorRingWidth
                color: "transparent"
                border.width: Roost.theme.cursorRingWidth
                border.color: Roost.theme.focus
            }
        }
    }

    // Text only, the ring of the focus around it.
    component PageLink: Button {
        id: link

        implicitHeight: Math.max(28, implicitContentHeight + topPadding + bottomPadding)
        leftPadding: 4
        rightPadding: 4
        font: Roost.theme.metaFont

        Keys.onReturnPressed: link.clicked()
        Keys.onEnterPressed: link.clicked()

        contentItem: Text {
            text: link.text
            font: link.font
            verticalAlignment: Text.AlignVCenter
            color: link.hovered ? Roost.theme.text : Roost.theme.textSecondary
        }

        background: Rectangle {
            radius: Roost.theme.radiusSmall
            color: "transparent"

            // The ring of the focus, outside with a gap of 2 px.
            Rectangle {
                objectName: "focusRing"
                anchors.fill: parent
                anchors.margins: -(2 + Roost.theme.cursorRingWidth)
                visible: link.visualFocus
                radius: Roost.theme.radiusSmall + 2 + Roost.theme.cursorRingWidth
                color: "transparent"
                border.width: Roost.theme.cursorRingWidth
                border.color: Roost.theme.focus
            }
        }
    }

    component PageField: TextField {
        implicitHeight: Math.max(38, contentHeight + topPadding + bottomPadding)
        leftPadding: 12
        rightPadding: 12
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

    FontMetrics {
        id: nameFont

        font: Roost.theme.terminalFont
    }

    // The commands of the document, a row of the list for each.
    ListModel {
        id: rows
    }

    ColumnLayout {
        id: column

        width: parent.width
        spacing: 8

        Label {
            text: "Notify when a session"
            font: Roost.theme.rowFont
            color: Roost.theme.textSecondary
        }

        Repeater {
            id: eventSwitches

            model: root.eventNames

            delegate: PageSwitch {
                required property string modelData

                objectName: modelData + "Switch"
                text: root.eventTitles[modelData]
                checked: root.defaultEvents.includes(modelData)
                onToggled: root.write({
                    "events": root.eventsOfSwitches()
                })
            }
        }

        Label {
            Layout.topMargin: 8
            text: "How"
            font: Roost.theme.rowFont
            color: Roost.theme.textSecondary
        }

        // The defaults until the document is read; showDocument() sets them.
        PageCheckBox {
            id: bannerBox

            objectName: "bannerBox"
            text: "Banner"
            checked: root.defaultDesktop
            onToggled: root.write({
                "desktop": checked
            })
        }

        PageCheckBox {
            id: soundBox

            objectName: "soundBox"
            text: "Sound"
            checked: root.defaultSound
            onToggled: root.write({
                "sound": checked
            })
        }

        PageCheckBox {
            id: customBox

            objectName: "customBox"
            text: "Custom commands"
            checked: root.defaultCustom
            onToggled: root.write({
                "custom": checked
            })
        }

        Label {
            objectName: "commandsHeading"
            Layout.topMargin: 16
            visible: customBox.checked
            text: "Commands"
            font: Roost.theme.titleFont
        }

        Label {
            objectName: "commandsHelp"
            Layout.fillWidth: true
            visible: customBox.checked
            text: "A command is a line you would type in Terminal. roost runs it when a session needs you, is done or fails. Put the session into it with the variables below, e.g. \"$ROOST_MESSAGE\"."
            font: Roost.theme.metaFont
            color: Roost.theme.textMuted
            wrapMode: Text.Wrap
        }

        PageLink {
            objectName: "variablesToggle"
            visible: customBox.checked
            leftPadding: 4 + 16 + 4
            text: "What can I use?"
            Accessible.name: "What can I use?"
            Accessible.description: root.variablesOpen ? "Shown" : "Hidden"
            onClicked: root.variablesOpen = !root.variablesOpen

            // Tabler Icons, icons/outline/chevron-down.svg and chevron-right.svg
            // (THIRD_PARTY_LICENSES).
            Icon {
                objectName: "variablesFoldMark"
                x: 4
                anchors.verticalCenter: parent.verticalCenter
                color: parent.hovered ? Roost.theme.text : Roost.theme.textSecondary
                paths: root.variablesOpen ? '<path d="M6 9l6 6l6 -6"/>' : '<path d="M9 6l6 6l-6 6"/>'
            }
        }

        ColumnLayout {
            objectName: "variablesList"
            Layout.fillWidth: true
            visible: root.variablesOpen && customBox.checked
            spacing: 4

            Repeater {
                model: root.variables

                delegate: RowLayout {
                    required property var modelData

                    Layout.fillWidth: true
                    spacing: 16

                    Label {
                        objectName: "variableName"
                        Layout.preferredWidth: root.variableNameWidth
                        Layout.alignment: Qt.AlignTop
                        text: modelData.name
                        font: Roost.theme.terminalFont
                        color: Roost.theme.text
                    }

                    Label {
                        objectName: "variableHelp"
                        Layout.fillWidth: true
                        Layout.alignment: Qt.AlignTop
                        text: modelData.help + " — e.g. " + modelData.sample
                        font: Roost.theme.metaFont
                        color: Roost.theme.textSecondary
                        wrapMode: Text.Wrap
                    }
                }
            }
        }

        Label {
            objectName: "variablesJson"
            Layout.fillWidth: true
            visible: root.variablesOpen && customBox.checked
            text: "The same values go to the command on stdin as one JSON object (event, title, cwd, …), for scripts and webhooks."
            font: Roost.theme.metaFont
            color: Roost.theme.textSecondary
            wrapMode: Text.Wrap
        }

        Label {
            objectName: "variablesSafety"
            Layout.fillWidth: true
            visible: customBox.checked
            text: "Session values reach the command only through the variables. Keep them in double quotes and never paste a session's text into the command itself."
            font: Roost.theme.metaFont
            color: Roost.theme.textMuted
            wrapMode: Text.Wrap
        }

        // The outcome of "Remove", which cannot be taken back otherwise: the
        // line stays (it does not fade, it is the only way back) until the
        // next change of the page or the closing of the window. It stands where
        // the command was (design.md §19, "Сообщения"): under the row that was
        // above it, at the head of the list for the first. One is made at a
        // time, so that there is one line to find.
        Component {
            id: undoLine

            RowLayout {
                objectName: "commandUndoLine"
                spacing: 8

                Component.onCompleted: root.undoItem = this

                Label {
                    objectName: "commandUndoText"
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    color: Roost.theme.textSecondary
                    text: root.removed === null ? "" : "Command \"" + root.removed.row.name + "\" removed"
                }

                PageButton {
                    objectName: "commandUndo"
                    text: "Undo"
                    Accessible.name: root.removed === null ? "Undo" : "Undo removing " + root.removed.row.name
                    onClicked: root.undoRemove()
                }
            }
        }

        Loader {
            Layout.fillWidth: true
            active: root.removed !== null && root.removed.index === 0 && customBox.checked
            visible: active
            sourceComponent: undoLine
        }

        Repeater {
            id: commands

            model: rows

            delegate: ColumnLayout {
                id: entry

                required property int index
                required property int rowId
                required property bool saved
                required property string name
                required property string run
                required property bool blocked
                required property bool done
                required property bool failed
                required property bool isEnabled

                function focusName() {
                    row.focusName();
                }

                Layout.fillWidth: true
                visible: customBox.checked
                spacing: column.spacing

                Rectangle {
                    id: row

                    objectName: "commandRow"
                    readonly property int index: entry.index
                    readonly property int rowId: entry.rowId
                    readonly property bool saved: entry.saved
                    readonly property string name: entry.name
                    readonly property string run: entry.run
                    readonly property bool blocked: entry.blocked
                    readonly property bool done: entry.done
                    readonly property bool failed: entry.failed
                    readonly property bool isEnabled: entry.isEnabled
                    // The refusal of the last edit of the name, "" for none.
                    property string problem: ""
                    // The error of the last Test, "" for none.
                    property string testError: ""
                    // A test is under way: asked, and its result is not here yet.
                    property bool testing: false
                    property real testedAfter: 0
                    property bool showAll: false
                    // The user has typed in the field and not finished: only then
                    // the field is the user's, otherwise it follows the document,
                    // focus or not.
                    property bool nameEdited: false
                    property bool runEdited: false
                    readonly property var result: root.results[name]

                    function focusName() {
                        nameField.forceActiveFocus(Qt.TabFocusReason);
                        nameField.selectAll();
                    }

                    function runTest() {
                        // The button stays on while a test runs (it would drop the
                        // keyboard), so a press then is ignored here.
                        if (testing) {
                            return;
                        }
                        testError = "";
                        testedAfter = root.isObject(result) && typeof result.at === "number" ? result.at : 0;
                        testing = true;
                        testTimeout.restart();
                        Roost.commands.run("notifications.test", {
                            "name": name
                        }, (error, reply) => {
                            if (error) {
                                testError = error.message;
                                testErrorLine.announce(testError);
                                testing = false;
                            } else if (!reply.ran.includes(name)) {
                                testError = "The command was not started.";
                                testErrorLine.announce(testError);
                                testing = false;
                            }
                        });
                    }

                    Layout.fillWidth: true
                    visible: customBox.checked
                    implicitHeight: rowColumn.implicitHeight + 24
                    radius: Roost.theme.radiusCard
                    color: Roost.theme.surface
                    border.width: 1
                    border.color: Roost.theme.line

                    // A field that the user is typing in keeps what is typed.
                    onNameChanged: {
                        problem = "";
                        if (!nameEdited) {
                            nameField.text = name;
                        }
                    }
                    onRunChanged: {
                        if (!runEdited) {
                            runField.text = run;
                        }
                    }
                    onBlockedChanged: blockedBox.checked = blocked
                    onDoneChanged: doneBox.checked = done
                    onFailedChanged: failedBox.checked = failed
                    onIsEnabledChanged: enabledSwitch.checked = isEnabled
                    // The result of the test is there: it is a run later than the
                    // one that was last seen.
                    onResultChanged: {
                        if (testing && root.isObject(result) && result.at !== testedAfter) {
                            testing = false;
                        }
                    }
                    Component.onCompleted: {
                        nameField.text = name;
                        runField.text = run;
                        blockedBox.checked = blocked;
                        doneBox.checked = done;
                        failedBox.checked = failed;
                        enabledSwitch.checked = isEnabled;
                    }

                    // A test that never gets its result must not leave the button
                    // off for ever. It is longer than the 10 s the backend lets a
                    // command run, so that the result of a command that timed out
                    // is there before this one fires.
                    Timer {
                        id: testTimeout

                        interval: 30000
                        onTriggered: row.testing = false
                    }

                    ColumnLayout {
                        id: rowColumn

                        anchors.fill: parent
                        anchors.margins: 12
                        spacing: 8

                        RowLayout {
                            Layout.fillWidth: true
                            spacing: 8

                            PageField {
                                id: nameField

                                objectName: "commandName"
                                Layout.preferredWidth: 160
                                placeholderText: "Name"
                                Accessible.name: "Name of command " + (row.index + 1)
                                onTextEdited: row.nameEdited = true
                                onEditingFinished: {
                                    if (!row.nameEdited) {
                                        return;
                                    }
                                    row.nameEdited = false;
                                    const text = nameField.text.trim();
                                    row.problem = root.nameProblem(row.index, text);
                                    if (row.problem !== "") {
                                        problemLine.announce(row.problem);
                                        nameField.text = row.name;
                                        return;
                                    }
                                    nameField.text = text;
                                    if (text !== row.name) {
                                        rows.setProperty(row.index, "name", text);
                                        if (root.isWritten(row.index)) {
                                            root.writeCommands();
                                        }
                                    }
                                }
                            }

                            PageField {
                                id: runField

                                objectName: "commandRun"
                                Layout.fillWidth: true
                                font: Roost.theme.terminalFont
                                placeholderText: root.placeholderCommand
                                Accessible.name: "Command line of " + row.name
                                onTextEdited: row.runEdited = true
                                onEditingFinished: {
                                    if (!row.runEdited) {
                                        return;
                                    }
                                    row.runEdited = false;
                                    if (runField.text !== row.run) {
                                        rows.setProperty(row.index, "run", runField.text);
                                        if (root.isWritten(row.index)) {
                                            root.writeCommands();
                                        }
                                    }
                                }
                            }
                        }

                        Flow {
                            Layout.fillWidth: true
                            spacing: 8

                            PageCheckBox {
                                id: blockedBox

                                objectName: "commandBlocked"
                                text: root.eventTitles["blocked"]
                                onToggled: {
                                    rows.setProperty(row.index, "blocked", checked);
                                    if (root.isWritten(row.index)) {
                                        root.writeCommands();
                                    }
                                }
                            }

                            PageCheckBox {
                                id: doneBox

                                objectName: "commandDone"
                                text: root.eventTitles["done"]
                                onToggled: {
                                    rows.setProperty(row.index, "done", checked);
                                    if (root.isWritten(row.index)) {
                                        root.writeCommands();
                                    }
                                }
                            }

                            PageCheckBox {
                                id: failedBox

                                objectName: "commandFailed"
                                text: root.eventTitles["failed"]
                                onToggled: {
                                    rows.setProperty(row.index, "failed", checked);
                                    if (root.isWritten(row.index)) {
                                        root.writeCommands();
                                    }
                                }
                            }

                            PageSwitch {
                                id: enabledSwitch

                                objectName: "commandEnabled"
                                text: "Enabled"
                                onToggled: {
                                    rows.setProperty(row.index, "isEnabled", checked);
                                    if (root.isWritten(row.index)) {
                                        root.writeCommands();
                                    }
                                }
                            }

                            PageButton {
                                objectName: "commandTest"
                                // The button stays on while the command runs (it
                                // would drop the keyboard): the word says it runs.
                                text: row.testing ? "Testing\u2026" : "Test"
                                // Not before the command is written: the backend
                                // runs what it has read.
                                enabled: root.writing === 0 && row.run !== ""
                                Accessible.name: "Test " + row.name
                                onClicked: row.runTest()
                            }

                            PageButton {
                                objectName: "commandRemove"
                                text: "Remove"
                                Accessible.name: "Remove " + row.name
                                onClicked: root.removeCommand(row.index)
                            }
                        }

                        Label {
                            objectName: "commandUnsaved"
                            Layout.fillWidth: true
                            visible: !row.saved && row.run === ""
                            text: !visible ? "" : runField.text === "" ? "Not saved until it has a command" : "Saved when you leave the field"
                            color: Roost.theme.textMuted
                            font: Roost.theme.metaFont
                        }

                        // The refusal and the error of a test are heard at each
                        // failure (`announce`, called where it is set), also one
                        // with the words of the one before.
                        Label {
                            id: problemLine

                            objectName: "commandProblem"
                            Layout.fillWidth: true
                            visible: text !== ""
                            textFormat: Text.PlainText
                            text: row.problem
                            color: Roost.theme.error
                            wrapMode: Text.Wrap
                            font: Roost.theme.metaFont
                            Accessible.role: Accessible.AlertMessage
                            Accessible.name: text

                            function announce(message) {
                                if (message !== "") {
                                    Accessible.announce(message, Accessible.Assertive);
                                }
                            }
                        }

                        Label {
                            id: testErrorLine

                            objectName: "commandTestError"
                            Layout.fillWidth: true
                            visible: text !== ""
                            textFormat: Text.PlainText
                            text: row.testError
                            color: Roost.theme.error
                            wrapMode: Text.Wrap
                            font: Roost.theme.metaFont
                            Accessible.role: Accessible.AlertMessage
                            Accessible.name: text

                            function announce(message) {
                                if (message !== "") {
                                    Accessible.announce(message, Accessible.Assertive);
                                }
                            }
                        }

                        Label {
                            objectName: "commandResult"
                            Layout.fillWidth: true
                            visible: text !== ""
                            textFormat: Text.PlainText
                            text: root.resultLine(row.result)
                            color: root.isObject(row.result) && row.result.exitCode === 0 ? Roost.theme.textSecondary : Roost.theme.warning
                            font: Roost.theme.metaFont
                            // The result of a test run, heard when it comes; a
                            // result that the page was made with is not news.
                            property bool announcing: false

                            Component.onCompleted: announcing = true
                            onTextChanged: shown => {
                                if (announcing && shown !== "") {
                                    Accessible.announce(shown, Accessible.Polite);
                                }
                            }
                        }

                        Label {
                            objectName: "commandStderr"
                            Layout.fillWidth: true
                            visible: text !== ""
                            textFormat: Text.PlainText
                            text: root.stderrTail(row.result, row.showAll)
                            color: Roost.theme.textSecondary
                            font: Roost.theme.terminalFont
                            wrapMode: Text.Wrap
                        }

                        PageLink {
                            objectName: "commandStderrToggle"
                            visible: root.stderrIsCut(row.result)
                            text: row.showAll ? "Show less" : "Show all"
                            onClicked: row.showAll = !row.showAll
                        }
                    }
                }

                // The place of the command that was removed, if it was below this row.
                Loader {
                    Layout.fillWidth: true
                    active: root.removed !== null && root.removed.index === entry.index + 1
                    visible: active
                    sourceComponent: undoLine
                }
            }
        }

        Connections {
            target: root.Window.window

            function onFrameSwapped() {
                root.revealUndo();
            }

            function onVisibleChanged() {
                if (root.Window.window && !root.Window.window.visible) {
                    root.removed = null;
                }
            }
        }

        PageButton {
            id: addButton

            objectName: "addCommand"
            visible: customBox.checked
            text: "Add command"
            onClicked: root.addCommand()
        }
    }

    // A write whose answer never comes must not keep the page from the
    // document for ever: after this long the writes are given up on, and the
    // document is read.
    Timer {
        id: writeWatchdog

        interval: 10000
        onTriggered: {
            console.warn("notifications settings: no answer to", root.writing, "write(s) of the document; reading it again");
            ++root.writeEpoch;
            root.writing = 0;
            root.read();
        }
    }

    Connections {
        target: Roost.store

        function onChanged(plugin, document) {
            if (plugin === root.pluginId && root.writing === 0) {
                root.showDocument(document);
            }
        }
    }
}
