import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Roost.Api

// The background work of the session in the footer of the chat (ChatPanel.qml):
// a count of the running subagents, and of the background shell commands and
// monitors, each with its own list in one popup: the button that opens it
// sets the kinds it shows (07-agent-adapters.md, "Фоновая работа").
// `chat.work` is what the backend sends in `status`: the running entries and
// those that ended a moment ago. A subagent that is done is gone
// from it; a shell or a monitor stays for `keepFinishedMs` with how it ended.
// The counts are of what runs; a finished one shows only when none of its kind
// runs, as "1 shell failed" or "1 shell done", so that it can be reached.
//
// Each count is a button that takes the focus; Enter or Space opens its list.
// Up and Down move the cursor, Enter or a click on a row asks the panel to show
// the chat of a subagent (`subagentRequested(id, title)`) or the call of a shell
// or a monitor (`callRequested(id)`) and closes, Escape or a press outside
// closes; the keyboard goes back to the button.
//
// With room beside the feed (`sideRoom`) the running subagents are in a small
// window there, always in sight, and not in the footer.
RowLayout {
    id: root

    objectName: "chatWork"

    // The ChatModel of the session, or null.
    property var chat: null
    // The room the popup may take: the panel's width less its margins.
    property real maxWidth: 480
    // Only the number of what runs beside the icon.
    property bool compact: false
    // One button for all the work, with the number of its entries.
    property bool merged: false
    // The place of the window of the subagents, and whether it is wide enough.
    property Item side: null
    property bool sideRoom: false
    onSideRoomChanged: refresh()

    // The panel shows the call of the entry `id` in the feed.
    signal callRequested(string id)
    // The panel shows the chat of the subagent that the call `id` started.
    signal subagentRequested(string id, string title)
    // A button was shown or hidden, or got or lost the keyboard.
    signal buttonChanged
    // The window of the subagents went away with the keyboard in it.
    signal keyboardLost

    readonly property int keepFinishedMs: 30000
    readonly property int rowHeight: 4 * Math.round(12 * Math.max(1, Roost.theme.fontScale))
    readonly property int maxRows: 8

    // The clock of the durations and of the end of a finished entry's stay: it
    // runs only while the list is open or an entry has ended.
    property double nowMs: Date.now()
    // Where nowMs is read from, ms since the epoch; a test sets its own.
    property var clock: () => Date.now()
    // The running subagents that the window beside the feed shows.
    property var sideAgents: []
    // The entries of the footer: the running ones and the recently finished, sorted
    // as the list shows them (subagents, shells, monitors). Replaced only when
    // the content changes, so the cursor of the list is not lost on a tick.
    property var shown: []
    property string shownSignature: ""

    readonly property int agents: count("agent", false)
    readonly property int shells: count("shell", false)
    readonly property int monitors: count("monitor", false)
    readonly property int shellsEnded: count("shell", true)
    readonly property int monitorsEnded: count("monitor", true)
    readonly property bool shellsFailed: shown.some(entry => entry.kind === "shell" && entry.failed === true)
    readonly property bool monitorsFailed: shown.some(entry => entry.kind === "monitor" && entry.failed === true)
    // The failures the one button tells: those of a kind of which nothing
    // runs, as the buttons of the kinds do.
    readonly property int toldFailed: shown.filter(entry => entry.failed === true && (entry.kind === "shell" && shells === 0 || entry.kind === "monitor" && monitors === 0)).length
    readonly property bool hasEnded: shown.some(entry => entry.endedAt !== undefined)

    // The entries of a kind that run, or that have ended.
    function count(kind, ended) {
        return shown.filter(entry => entry.kind === kind && (entry.endedAt !== undefined) === ended).length;
    }

    // "2 shells" while some run; else how the finished ones ended, "1 shell
    // failed", "1 shell stopped", "2 shells: 1 failed, 1 done".
    // `short` is for the bar, which asks before it sets `compact`.
    function words(running, noun, short) {
        if (running > 0) {
            return (short ?? compact) ? String(running) : plural(running, noun);
        }
        const ended = shown.filter(entry => entry.kind === noun && entry.endedAt !== undefined);
        const failed = ended.filter(entry => entry.failed === true).length;
        const stopped = ended.filter(entry => entry.failed !== true && entry.outcome === "stopped").length;
        const parts = [[failed, "failed"], [stopped, "stopped"], [ended.length - failed - stopped, "done"]].filter(part => part[0] > 0);
        return parts.length === 1 ? plural(ended.length, noun) + " " + parts[0][1] : plural(ended.length, noun) + ": " + parts.map(part => part[0] + " " + part[1]).join(", ");
    }

    // The first button in sight, or null.
    function shownButton() {
        return [workButton, agentsButton, tasksButton].find(button => button.visible) ?? null;
    }

    function plural(number, word) {
        return number + " " + word + (number === 1 ? "" : "s");
    }

    // {id, kind, section, title, meta, startedAt, endedAt, failed} of a row.
    function rowOf(entry) {
        const section = {
            "agent": "Subagents",
            "shell": "Shells",
            "monitor": "Monitors"
        }[entry.kind];
        let meta;
        if (entry.kind === "agent") {
            meta = [entry.type || "agent", entry.background ? "background" : "foreground", entry.step || ""];
        } else {
            meta = [entry.endedAt === undefined ? "running" : entry.outcome];
        }
        return {
            "id": entry.id,
            "kind": entry.kind,
            "section": section,
            "title": entry.title,
            "meta": meta.filter(part => part !== "").join(" · "),
            "startedAt": entry.startedAt,
            "endedAt": entry.endedAt,
            "failed": entry.failed === true
        };
    }

    function refresh() {
        nowMs = clock();
        const kept = (chat !== null ? chat.work : []).filter(entry => entry.endedAt === undefined || nowMs - entry.endedAt <= keepFinishedMs);
        // Not sort(): in QML it does not keep the order of equal entries.
        const next = [].concat(...["agent", "shell", "monitor"].map(kind => kept.filter(entry => entry.kind === kind)));
        const beside = entry => sideRoom && entry.kind === "agent";
        const signature = JSON.stringify([sideRoom, next]);
        if (signature !== shownSignature) {
            shownSignature = signature;
            shown = next.filter(entry => !beside(entry));
            // The view goes to its start when its model is replaced.
            const cursor = sideList.cursorId;
            const scrolled = sideList.contentY;
            sideAgents = next.filter(entry => beside(entry) && entry.endedAt === undefined);
            sideList.restore(cursor, scrolled);
        }
    }

    // 42s, 3m 05s, 1h 02m.
    function duration(ms) {
        const seconds = Math.max(0, Math.floor(ms / 1000));
        const pad = number => (number < 10 ? "0" : "") + number;
        if (seconds < 60) {
            return seconds + "s";
        }
        if (seconds < 3600) {
            return Math.floor(seconds / 60) + "m " + pad(seconds % 60) + "s";
        }
        return Math.floor(seconds / 3600) + "h " + pad(Math.floor(seconds / 60) % 60) + "m";
    }

    Component.onCompleted: refresh()
    onChatChanged: refresh()

    Connections {
        target: root.chat

        function onStatusChanged() {
            root.refresh();
        }
    }

    Timer {
        interval: 1000
        repeat: true
        running: root.hasEnded || popup.opened || sideWindow.visible
        onTriggered: root.refresh()
    }

    // A count in the footer: the icon and the words, flat; the ring of the
    // focus is the one of the buttons of the chat.
    component FooterButton: Button {
        id: control

        flat: true
        padding: Roost.theme.spaceSmall
        leftPadding: Roost.theme.space
        rightPadding: Roost.theme.space
        font: Roost.theme.metaFont
        focusPolicy: Qt.StrongFocus
        // The room its content needs when its texts are cut to nothing: the
        // icons.
        property real contentMinimum: 18
        // The kinds of entries its list shows.
        property var listKinds: []
        readonly property string barKind: "work"
        onVisibleChanged: root.buttonChanged()
        onActiveFocusChanged: root.buttonChanged()
        // Shrinks in a narrow panel, its texts elide.
        Layout.fillWidth: true
        Layout.maximumWidth: implicitWidth
        Layout.minimumWidth: leftPadding + rightPadding + contentMinimum
        onClicked: {
            popup.kinds = listKinds;
            popup.open();
        }
        Keys.onReturnPressed: clicked()
        Keys.onEnterPressed: clicked()

        background: Rectangle {
            radius: Roost.theme.radiusSmall
            color: control.down ? Roost.theme.pressedBackground : control.hovered ? Roost.theme.hoverBackground : "transparent"

            Rectangle {
                anchors.fill: parent
                anchors.margins: -(2 + Roost.theme.cursorRingWidth)
                visible: control.visualFocus
                radius: Roost.theme.radiusSmall + 2 + Roost.theme.cursorRingWidth
                color: "transparent"
                border.width: Roost.theme.cursorRingWidth
                border.color: Roost.theme.focus
            }
        }
    }

    // A group of a button: the icon and its words.
    component Group: RowLayout {
        id: group

        property string paths
        property string words
        // The objectName of the words, for tests.
        property string wordsName
        property color tint: Roost.theme.textSecondary

        // The icon and its gap: what is left when the words are cut.
        readonly property real compactWidth: Math.round(14 * Roost.theme.fontScale) + spacing

        spacing: Roost.theme.spaceSmall
        Layout.fillWidth: true
        Layout.maximumWidth: implicitWidth

        Icon {
            size: Math.round(14 * Roost.theme.fontScale)
            color: group.tint
            paths: group.paths
        }

        Text {
            objectName: group.wordsName
            Layout.fillWidth: true
            Layout.minimumWidth: 0
            text: group.words
            textFormat: Text.PlainText
            elide: Text.ElideRight
            font: Roost.theme.metaFont
            color: group.tint
        }
    }

    Item {
        Layout.fillWidth: true
        Layout.minimumWidth: 0
    }

    FooterButton {
        id: agentsButton

        objectName: "chatFooterAgents"
        listKinds: ["agent"]
        visible: !root.merged && root.agents > 0
        Accessible.name: root.plural(root.agents, "agent") + ", show the list"
        ToolTip.visible: hovered
        ToolTip.delay: 600
        ToolTip.text: "Running subagents"

        // Tabler Icons, icons/outline/robot.svg (THIRD_PARTY_LICENSES).
        contentItem: Group {
            wordsName: "chatFooterAgentsText"
            words: root.compact ? String(root.agents) : root.plural(root.agents, "agent")
            paths: '<path d="M6 6a2 2 0 0 1 2 -2h8a2 2 0 0 1 2 2v4a2 2 0 0 1 -2 2h-8a2 2 0 0 1 -2 -2l0 -4"/><path d="M12 2v2"/><path d="M9 12v9"/><path d="M15 12v9"/><path d="M5 16l4 -2"/><path d="M15 14l4 2"/><path d="M9 18h6"/><path d="M10 8v.01"/><path d="M14 8v.01"/>'
        }
    }

    FooterButton {
        id: tasksButton

        objectName: "chatFooterTasks"
        listKinds: ["shell", "monitor"]
        visible: !root.merged && root.shells + root.shellsEnded + root.monitors + root.monitorsEnded > 0
        contentMinimum: (root.shells + root.shellsEnded > 0 ? groupShells.compactWidth : 0) + (root.monitors + root.monitorsEnded > 0 ? groupMonitors.compactWidth : 0) + (root.shells + root.shellsEnded > 0 && root.monitors + root.monitorsEnded > 0 ? dot.implicitWidth + 12 : 0)
        Accessible.name: [root.shells + root.shellsEnded > 0 ? groupShells.words : "", root.monitors + root.monitorsEnded > 0 ? groupMonitors.words : ""].filter(part => part !== "").join(", ") + ", show the list"
        ToolTip.visible: hovered
        ToolTip.delay: 600
        ToolTip.text: "Background shells and monitors"

        contentItem: RowLayout {
            spacing: Roost.theme.spaceSmall

            // Tabler Icons, icons/outline/terminal-2.svg.
            Group {
                id: groupShells

                wordsName: "chatFooterShellsText"
                visible: root.shells + root.shellsEnded > 0
                words: root.words(root.shells, "shell")
                tint: root.shells === 0 && root.shellsFailed ? Roost.theme.error : Roost.theme.textSecondary
                paths: '<path d="M8 9l3 3l-3 3"/><path d="M13 15l3 0"/><path d="M3 6a2 2 0 0 1 2 -2h14a2 2 0 0 1 2 2v12a2 2 0 0 1 -2 2h-14a2 2 0 0 1 -2 -2l0 -12"/>'
            }

            Text {
                id: dot

                // The icon after it has room of its own inside; the count
                // before it has none.
                Layout.leftMargin: Roost.theme.spaceSmall
                visible: root.shells + root.shellsEnded > 0 && root.monitors + root.monitorsEnded > 0
                text: "·"
                font: Roost.theme.metaFont
                color: Roost.theme.textSecondary
            }

            // Tabler Icons, icons/outline/eye.svg.
            Group {
                id: groupMonitors

                wordsName: "chatFooterMonitorsText"
                visible: root.monitors + root.monitorsEnded > 0
                words: root.words(root.monitors, "monitor")
                tint: root.monitors === 0 && root.monitorsFailed ? Roost.theme.error : Roost.theme.textSecondary
                paths: '<path d="M10 12a2 2 0 1 0 4 0a2 2 0 0 0 -4 0"/><path d="M21 12c-2.4 4 -5.4 6 -9 6c-3.6 0 -6.6 -2 -9 -6c2.4 -4 5.4 -6 9 -6c3.6 0 6.6 2 9 6"/>'
            }
        }
    }

    FooterButton {
        id: workButton

        objectName: "chatFooterWork"
        listKinds: ["agent", "shell", "monitor"]
        visible: root.merged && root.shown.length > 0
        Accessible.name: root.plural(root.shown.length, "background task") + (root.toldFailed > 0 ? ", " + root.toldFailed + " failed" : "") + ", show the list"
        ToolTip.visible: hovered
        ToolTip.delay: 600
        ToolTip.text: "Background work"

        contentItem: Group {
            wordsName: "chatFooterWorkText"
            words: String(root.shown.length)
            tint: root.toldFailed > 0 ? Roost.theme.error : Roost.theme.textSecondary
            // Tabler Icons, icons/outline/alert-triangle.svg: a failure is not
            // told by the colour alone.
            paths: root.toldFailed > 0 ? '<path d="M12 9v4"/><path d="M10.363 3.591l-8.106 13.534a1.914 1.914 0 0 0 1.636 2.871h16.214a1.914 1.914 0 0 0 1.636 -2.87l-8.106 -13.536a1.914 1.914 0 0 0 -3.274 0z"/><path d="M12 16h.01"/>' : popup.iconPaths(root.shown.length > 0 ? root.shown[0].kind : "agent")
        }
    }

    Popup {
        id: popup

        // The kinds the list shows, set by the button that opens it.
        property var kinds: ["agent", "shell", "monitor"]
        readonly property var rows: root.shown.filter(entry => kinds.includes(entry.kind)).map(entry => root.rowOf(entry))
        // The rows are of more than one kind: only then they have headers.
        readonly property bool sectioned: rows.some(row => row.kind !== rows[0].kind)
        property string cursorId: ""

        // Tabler Icons: robot, terminal-2, eye (as in the buttons).
        function iconPaths(kind) {
            return {
                "agent": '<path d="M6 6a2 2 0 0 1 2 -2h8a2 2 0 0 1 2 2v4a2 2 0 0 1 -2 2h-8a2 2 0 0 1 -2 -2l0 -4"/><path d="M12 2v2"/><path d="M9 12v9"/><path d="M15 12v9"/><path d="M5 16l4 -2"/><path d="M15 14l4 2"/><path d="M9 18h6"/><path d="M10 8v.01"/><path d="M14 8v.01"/>',
                "shell": '<path d="M8 9l3 3l-3 3"/><path d="M13 15l3 0"/><path d="M3 6a2 2 0 0 1 2 -2h14a2 2 0 0 1 2 2v12a2 2 0 0 1 -2 2h-14a2 2 0 0 1 -2 -2l0 -12"/>',
                "monitor": '<path d="M10 12a2 2 0 1 0 4 0a2 2 0 0 0 -4 0"/><path d="M21 12c-2.4 4 -5.4 6 -9 6c-3.6 0 -6.6 -2 -9 -6c2.4 -4 5.4 -6 9 -6c3.6 0 6.6 2 9 6"/>'
            }[kind];
        }

        objectName: "chatWorkPopup"
        parent: root
        width: Math.min(480, root.maxWidth)
        x: root.width - width
        y: -height - 4
        padding: Roost.theme.spaceSmall
        focus: true
        // Modal as the list of the pull requests: a press outside closes and
        // does not act on what lies under it.
        modal: true
        Overlay.modal: Rectangle {
            color: Roost.theme.scrim
        }
        closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
        onOpened: {
            list.currentIndex = rows.length > 0 ? 0 : -1;
            list.forceActiveFocus();
        }
        onClosed: cursorId = ""
        onRowsChanged: {
            if (rows.length === 0) {
                close();
                return;
            }
            // The cursor stays on its entry.
            const at = rows.findIndex(row => row.id === cursorId);
            list.currentIndex = at >= 0 ? at : Math.min(Math.max(list.currentIndex, 0), rows.length - 1);
        }

        background: Item {
            Repeater {
                model: 3

                Rectangle {
                    required property int index

                    anchors.fill: parent
                    anchors.margins: -(index + 1)
                    anchors.topMargin: -(index + 1) + 2
                    anchors.bottomMargin: -(index + 1) - 2
                    radius: Roost.theme.radiusControl + index + 1
                    color: Roost.theme.shadow
                    opacity: 0.04
                }
            }

            Rectangle {
                anchors.fill: parent
                radius: Roost.theme.radiusControl
                color: Roost.theme.surface
                border.width: 1
                border.color: Roost.theme.line
            }
        }

        contentItem: ListView {
            id: list

            objectName: "chatWorkList"
            implicitHeight: Math.max(1, Math.min(contentHeight, root.maxRows * root.rowHeight))
            model: popup.rows
            clip: true
            boundsBehavior: Flickable.StopAtBounds
            keyNavigationEnabled: false
            highlightMoveDuration: 0
            ScrollBar.vertical: ScrollBar {}
            Accessible.role: Accessible.List
            Accessible.name: popup.kinds.includes("agent") ? "Subagents" : "Shells and monitors"
            onCurrentIndexChanged: popup.cursorId = currentIndex >= 0 && currentIndex < popup.rows.length ? popup.rows[currentIndex].id : ""

            Keys.onUpPressed: currentIndex = Math.max(0, currentIndex - 1)
            Keys.onDownPressed: currentIndex = Math.min(count - 1, currentIndex + 1)
            Keys.onReturnPressed: accept()
            Keys.onEnterPressed: accept()

            function accept() {
                if (currentIndex < 0 || currentIndex >= popup.rows.length) {
                    return;
                }
                const entry = popup.rows[currentIndex];
                popup.close();
                if (entry.kind === "agent") {
                    root.subagentRequested(entry.id, entry.title);
                } else {
                    root.callRequested(entry.id);
                }
            }

            // Headers only when the rows are of more than one kind.
            section.property: popup.sectioned ? "section" : ""
            section.criteria: ViewSection.FullString
            section.delegate: Text {
                required property string section

                width: ListView.view.width
                height: Math.max(24, implicitHeight + 8)
                leftPadding: Roost.theme.space
                verticalAlignment: Text.AlignVCenter
                text: section
                textFormat: Text.PlainText
                font: Roost.theme.metaFont
                color: Roost.theme.textMuted
            }

            delegate: WorkRow {}
        }
    }

    // A row of a list of the work; the list has accept().
    component WorkRow: Item {
        id: row

        required property int index
        required property var modelData
        readonly property bool ended: modelData.endedAt !== undefined
        readonly property color tint: modelData.failed ? Roost.theme.error : Roost.theme.textSecondary
        readonly property string time: modelData.startedAt > 0 ? root.duration((ended ? modelData.endedAt : root.nowMs) - modelData.startedAt) : ""

        // All rows of the window are subagents: no picture for each.
        property bool pictured: true
        readonly property alias hovered: hover.hovered
        // The cursor of the list is on the row, and is shown.
        property bool marked: ListView.isCurrentItem

        objectName: "chatWorkRow"
        width: ListView.view.width
        height: root.rowHeight
        Accessible.role: Accessible.ListItem
        Accessible.name: [modelData.title, modelData.meta, time].filter(part => part !== "").join(", ")

        Rectangle {
            anchors.fill: parent
            radius: Roost.theme.radiusControl
            color: row.marked ? Roost.theme.hoverBackground : "transparent"
        }

        RowLayout {
            anchors.fill: parent
            anchors.leftMargin: Roost.theme.space
            anchors.rightMargin: Roost.theme.space
            spacing: Roost.theme.space

            Icon {
                objectName: "chatWorkIcon"
                visible: row.pictured
                color: row.tint
                paths: popup.iconPaths(row.modelData.kind)
            }

            ColumnLayout {
                Layout.fillWidth: true
                Layout.minimumWidth: 0
                spacing: 0

                Text {
                    objectName: "chatWorkTitle"
                    Layout.fillWidth: true
                    text: row.modelData.title
                    textFormat: Text.PlainText
                    font: Roost.theme.rowFont
                    color: Roost.theme.text
                    elide: Text.ElideRight
                }

                Text {
                    objectName: "chatWorkMeta"
                    Layout.fillWidth: true
                    text: row.modelData.meta
                    textFormat: Text.PlainText
                    font: Roost.theme.metaFont
                    color: row.tint
                    elide: Text.ElideRight
                }
            }

            Text {
                objectName: "chatWorkTime"
                visible: row.time !== ""
                text: row.time
                textFormat: Text.PlainText
                font: Roost.theme.withWeight(Roost.theme.metaFont, Font.Normal, true)
                color: Roost.theme.textSecondary
            }
        }

        HoverHandler {
            id: hover

            onHoveredChanged: {
                if (hovered) {
                    row.ListView.view.currentIndex = row.index;
                }
            }
        }

        TapHandler {
            onTapped: {
                row.ListView.view.currentIndex = row.index;
                row.ListView.view.accept();
            }
        }

        ToolTip.visible: hover.hovered && row.modelData.title !== ""
        ToolTip.text: row.modelData.title
        ToolTip.delay: 600
    }

    // The window beside the feed. Tab reaches its list, the arrows and Enter go
    // as in the popup.
    Rectangle {
        id: sideWindow

        objectName: "chatSubagentsWindow"
        parent: root.side
        width: parent?.width ?? 0
        height: Math.min(parent?.height ?? 0, sideTitle.height + sideList.contentHeight + 2 * Roost.theme.spaceSmall, sideTitle.height + root.maxRows * root.rowHeight + 2 * Roost.theme.spaceSmall)
        visible: root.sideRoom && root.sideAgents.length > 0
        // A hidden item keeps the keyboard. Not when the whole panel is hidden.
        onVisibleChanged: {
            if (!visible && sideList.activeFocus && root.side.visible) {
                root.keyboardLost();
            }
        }
        radius: Roost.theme.radiusControl
        color: Roost.theme.surface
        border.width: sideList.activeFocus ? Roost.theme.cursorRingWidth : 1
        border.color: sideList.activeFocus ? Roost.theme.focus : Roost.theme.line

        Text {
            id: sideTitle

            x: Roost.theme.spaceSmall
            y: Roost.theme.spaceSmall
            width: parent.width - 2 * x
            height: Math.max(24, implicitHeight + 8)
            leftPadding: Roost.theme.space
            verticalAlignment: Text.AlignVCenter
            text: "Subagents"
            textFormat: Text.PlainText
            elide: Text.ElideRight
            font: Roost.theme.metaFont
            color: Roost.theme.textMuted
        }

        ListView {
            id: sideList

            // The entry under the cursor.
            property string cursorId: ""

            function restore(id, scrolled) {
                forceLayout();
                currentIndex = Math.max(0, root.sideAgents.findIndex(entry => entry.id === id));
                cursorId = root.sideAgents[currentIndex]?.id ?? "";
                contentY = Math.max(0, Math.min(scrolled, contentHeight - height));
            }

            function accept() {
                const entry = root.sideAgents[currentIndex];
                if (entry !== undefined) {
                    root.subagentRequested(entry.id, entry.title);
                }
            }

            objectName: "chatSubagentsList"
            anchors.fill: parent
            anchors.margins: Roost.theme.spaceSmall
            anchors.topMargin: Roost.theme.spaceSmall + sideTitle.height
            model: root.sideAgents.map(entry => root.rowOf(entry))
            clip: true
            boundsBehavior: Flickable.StopAtBounds
            interactive: contentHeight > height
            keyNavigationEnabled: false
            highlightMoveDuration: 0
            activeFocusOnTab: true
            ScrollBar.vertical: ScrollBar {}
            Accessible.role: Accessible.List
            Accessible.name: "Subagents"
            onCurrentIndexChanged: cursorId = root.sideAgents[currentIndex]?.id ?? ""

            Keys.onUpPressed: currentIndex = Math.max(0, currentIndex - 1)
            Keys.onDownPressed: currentIndex = Math.min(count - 1, currentIndex + 1)
            Keys.onReturnPressed: accept()
            Keys.onEnterPressed: accept()

            delegate: WorkRow {
                pictured: false
                marked: ListView.isCurrentItem && (sideList.activeFocus || hovered)
            }
        }
    }
}
