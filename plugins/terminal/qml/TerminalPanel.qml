import QtQuick
import QtQuick.Controls
import Roost.Api

// The panel terminal.view: the session chosen in the list, shown in a
// TerminalItem under a head (76 high at least) with the session's title and meta line
// the icon button of the lists on the left. The shell writes `session`; the item
// opens it and reports how it stands. Enter reopens a session that ended or
// failed to open.
FocusScope {
    id: root

    // A SessionRef, {agent, id}, or null; the input of the panel.
    property var session: null

    // The agent respawned `ref`: the shell calls this (the list panel's signal
    // `respawned`). When the panel shows that session the old attach is ending
    // or has ended, and the session is opened again as soon as it has: a new
    // attach shows the new run. Not for another session; the wish lapses after
    // `reopenWaitMs` or when another session is shown.
    function reopenWhenEnded(ref) {
        if (!ref || !session || ref.agent !== session.agent || ref.id !== session.id) {
            return;
        }
        if (terminal.status === "ended" || terminal.status === "failed") {
            terminal.reopen();
            return;
        }
        reopenWanted = true;
        reopenTimer.restart();
    }

    property bool reopenWanted: false
    property int reopenWaitMs: 10000
    onSessionChanged: {
        reopenWanted = false;
        refreshAll();
    }

    // {title, cwd, state} of the shown session in Roost.sessions, or null when
    // it is not listed (yet) or the window has no API; the roles are the fields
    // of sessions.list in order: agent, id, title, cwd, state.
    property var info: null

    // The shown session in rows `first`..`last` of Roost.sessions: its
    // {title, cwd, state}, or null if it is not there.
    function findInfo(first, last) {
        let found = null;
        if (session && Roost.sessions !== null) {
            const count = Roost.sessions.rowCount();
            for (let row = Math.max(0, first); row <= Math.min(last, count - 1); ++row) {
                const at = Roost.sessions.index(row, 0);
                if (Roost.sessions.data(at, Qt.UserRole) === session.agent && Roost.sessions.data(at, Qt.UserRole + 1) === session.id) {
                    found = {
                        "title": Roost.sessions.data(at, Qt.UserRole + 2),
                        "cwd": Roost.sessions.data(at, Qt.UserRole + 3),
                        "state": Roost.sessions.data(at, Qt.UserRole + 4)
                    };
                    break;
                }
            }
        }
        return found;
    }

    // The whole model, for a change of the session or of the rows.
    function refreshAll() {
        setInfo(findInfo(0, Number.MAX_SAFE_INTEGER));
    }

    // A change of rows `first`..`last`: a row is replaced by remove and insert,
    // never by a change of its agent and id, so only a row that is the session
    // can bring news of it.
    function refreshRows(first, last) {
        const found = findInfo(first, last);
        if (found !== null) {
            setInfo(found);
        }
    }

    // `info` changes only when the title, cwd or state does: the bindings of
    // the head wake on an assignment, equal or not.
    function setInfo(found) {
        const same = found === null || info === null ? found === info : found.title === info.title && found.cwd === info.cwd && found.state === info.state;
        if (!same) {
            info = found;
        }
    }

    // One line of plain text: the controls and the line breaks of a title or
    // a cwd become spaces. The twin of `oneLine` in SessionsPanel.qml: plugins
    // cannot share QML code, so the function is copied.
    function oneLine(text) {
        return String(text).replace(/[\u0000-\u001f\u007f-\u009f\u2028\u2029]/g, " ");
    }

    // The words of the meta line; the twin of `stateWord` in SessionsPanel.qml.
    function stateWord(state) {
        return state === "blocked" || state === "needs_input" ? "waiting" : state;
    }

    // The id prefix of the one-shot ref of a start that claude refused for an
    // untrusted folder (the adapter of the claude plugin makes it). The ref is
    // in no list, and the panel gets no other signal that it is a start and
    // not a session, so it is matched by this prefix. One place.
    readonly property string pendingPrefix: "pending-"

    // True while the shown ref is such a start.
    readonly property bool isPending: !!session && String(session.id).startsWith(pendingPrefix)

    // The head: the title the list shows for the session (its id, if it has
    // none), "Trusting a folder…" for a pending start (the folder is not in
    // the ref, and no contract carries it here), or the placeholder without
    // a session.
    readonly property string headTitle: {
        if (!session) {
            return "No session";
        }
        if (isPending && !info) {
            return "Trusting a folder\u2026";
        }
        return oneLine(info && info.title ? info.title : session.id);
    }

    // `state · cwd`, as the row of the list; empty without a listed session.
    readonly property string headMeta: {
        if (!session || !info) {
            return "";
        }
        return oneLine([stateWord(info.state), info.cwd].filter(part => part).join(" · "));
    }

    // The pull request of the shown session: the newest open one of the list
    // in the document of the plugin `pulls` ({"<agent>/<id>": [{number, title,
    // state, draft, url, checks, review}]}), as the list reads it
    // (SessionsPanel.qml: plugins cannot share QML code, so the words are
    // copied). null without a session, without that plugin or while the
    // session has no pull request.
    property var pulls: ({})
    readonly property var pull: {
        const list = session ? (pulls[session.agent + "/" + session.id] ?? []) : [];
        return list.find(one => one.state === "open") ?? list[0] ?? null;
    }

    function readPulls() {
        Roost.store.get("pulls", (error, result) => {
            root.pulls = error ? {} : (result.document.pulls ?? {});
        });
    }

    // The words of the mark: what needs a look first.
    function pullWord(pull) {
        if (pull.state === "merged" || pull.state === "closed") {
            return pull.state;
        }
        if (pull.checks === "failing") {
            return "failing";
        }
        if (pull.review === "changes_requested") {
            return "changes requested";
        }
        return pull.checks === "pending" || pull.checks === "passing" ? pull.checks : "";
    }

    readonly property string pullText: pull === null ? "" : "#" + pull.number + (pullWord(pull) === "" ? "" : " " + pullWord(pull))

    readonly property color pullColor: {
        const said = pull === null ? "" : pullWord(pull);
        if (said === "failing" || said === "changes requested") {
            return Roost.theme.stateFailed;
        }
        if (said === "pending") {
            return Roost.theme.attention;
        }
        return said === "merged" || said === "closed" ? Roost.theme.textMuted : Roost.theme.textSecondary;
    }

    // Opens the pull request of the shown session (the command pulls.open, a
    // click on the mark). Only a web address: the url is what `gh` printed.
    function openPull() {
        if (pull !== null && String(pull.url).startsWith("https://")) {
            Qt.openUrlExternally(pull.url);
        }
    }

    Connections {
        target: Roost

        function onConnectedChanged() {
            if (Roost.connected) {
                root.readPulls();
            }
        }
    }

    Connections {
        target: Roost.store

        function onChanged(plugin, document) {
            if (plugin === "pulls") {
                root.pulls = document.pulls ?? {};
            }
        }
    }

    Connections {
        target: Roost.sessions

        function onModelReset() {
            root.refreshAll();
        }
        function onRowsInserted() {
            root.refreshAll();
        }
        function onRowsRemoved() {
            root.refreshAll();
        }
        function onDataChanged(topLeft, bottomRight) {
            root.refreshRows(topLeft.row, bottomRight.row);
        }
    }

    // The command terminal.copy (declared by the manifest of the plugin
    // `shell`, which gives it Cmd+C and Ctrl+Shift+C in this panel) copies the
    // selection; terminal.paste (Cmd+V and Ctrl+Shift+V) pastes the clipboard.
    // They go when the panel does. The item still copies and pastes on the
    // same keys by itself (IsCopyShortcut, IsPasteShortcut) whenever the table
    // does not take the key. With two terminal panels the one that has the focus runs, else the
    // later registration.
    // `Roost.commands` is null in a window that has no API (some tests).
    Component.onCompleted: {
        if (Roost.commands !== null) {
            Roost.commands.registerCommand("terminal.copy", () => terminal.copy());
            // The text-editing keys of macOS, as Ghostty binds them by
            // default (they apply in every keyboard mode of the program):
            // Ctrl+A, Ctrl+E, Ctrl+U, ESC b, ESC f.
            Roost.commands.registerCommand("terminal.lineStart", () => terminal.sendText("\x01"));
            Roost.commands.registerCommand("terminal.lineEnd", () => terminal.sendText("\x05"));
            Roost.commands.registerCommand("terminal.deleteToLineStart", () => terminal.sendText("\x15"));
            Roost.commands.registerCommand("terminal.wordLeft", () => terminal.sendText("\x1bb"));
            Roost.commands.registerCommand("terminal.wordRight", () => terminal.sendText("\x1bf"));
            Roost.commands.registerCommand("terminal.paste", () => terminal.pasteClipboard());
            Roost.commands.registerCommand("pulls.open", () => openPull());
        }
        if (Roost.connected) {
            readPulls();
        }
        registerSessionCommands();
        refreshAll();
    }

    // The agent's commands over one session (`<agent>.stop`, `.remove` and
    // `.respawn`), which the list runs with `{session}`. Without args they act
    // on the session shown here, when the keyboard is in this panel (the keys
    // of respawn and remove, the palette); otherwise they do nothing: a key
    // pressed in the list, in a terminal that shows no session or another
    // agent's, is no order for any session, and must not reach roostd, which
    // would answer that the command takes {session}. A run with args is not
    // this panel's: it declines, and the command goes on to roostd. They are
    // registered for every agent that offers them, whatever the session shown,
    // and again when the plugins change. Nothing to unregister: the handler of
    // an agent that is gone is never asked.
    property var sessionCommandIds: ({})

    readonly property var sessionVerbs: ["stop", "remove", "respawn"]

    function registerSessionCommands() {
        if (Roost.commands === null) {
            return;
        }
        Roost.call("plugins.list", {}, (error, result) => {
            if (error) {
                console.info("terminal: cannot list the agents: " + (error.message ?? error));
                return;
            }
            for (const entry of Roost.agentCommandIds(result, sessionVerbs)) {
                if (!sessionCommandIds[entry.id]) {
                    sessionCommandIds[entry.id] = true;
                    Roost.commands.registerCommand(entry.id, args => sessionCommand(entry.agent, entry.verb, args));
                }
            }
        });
    }

    Connections {
        target: Roost

        function onPluginsChanged() {
            root.registerSessionCommands();
        }
    }

    // The handler of `<agent>.<verb>`; what it returns is the answer of the
    // command (null), or `decline`.
    function sessionCommand(agent, verb, args) {
        if (args !== undefined && args !== null) {
            return Roost.commands.decline;
        }
        // A key pressed in the list does not act on a terminal, whatever
        // panel the window noted last; a start that is no session yet, no
        // session, and a session of another agent have nothing to act on.
        if (!session || session.agent !== agent || !activeFocus || isPending) {
            return null;
        }
        const ref = {
            "agent": session.agent,
            "id": session.id
        };
        if (verb === "remove") {
            removeRequested(ref);
        } else if (verb === "respawn") {
            respawnRequested(ref);
        } else {
            Roost.commands.runByPerson(agent + "." + verb, {
                "session": ref.id
            });
        }
        return null;
    }

    // The shown session is to be removed, or respawned: the list that feeds
    // this panel asks for it in its dialog (the shell connects the two; a
    // panel that is fed by no list does nothing). A respawn that the list ran
    // and that succeeded tells the panel to wait for the session to come back
    // (`reopenWhenEnded`), as for a respawn of the list's own key. `ref` is
    // the {agent, id} shown.
    signal removeRequested(var ref)
    signal respawnRequested(var ref)

    // The head, on the card: the icon button of the lists, then title and meta
    // on the left. It has no fill: the card paints `surface` under it, and a
    // square of its own would stick out of the arc of the card's corners. The
    // buttons take no focus, so a click leaves the keyboard in the terminal
    // (as the buttons of the tab bar, TabNode.qml). It is 76 high, or as high
    // as the two lines with the padding above and below when a large font of
    // the interface needs more.
    Item {
        id: head

        objectName: "terminalHead"
        anchors.top: parent.top
        anchors.left: parent.left
        anchors.right: parent.right
        height: Math.max(76, heading.implicitHeight + 2 * Roost.theme.panelPadding)
        // Where the title starts: after the button of the lists.
        readonly property real headingX: listsButton.x + listsButton.width + 8

        // Hides or shows the session lists of the window. At the left, as an
        // icon, so that it stays in a narrow head: it is the visible way back
        // for the lists (19-ux.md, "Скрытое возвращается несколькими
        // путями"). Tabler Icons, icons/outline/layout-sidebar.svg.
        HeadButton {
            id: listsButton

            objectName: "listsButton"
            anchors.left: parent.left
            anchors.leftMargin: Roost.theme.panelPadding
            anchors.verticalCenter: parent.verticalCenter
            text: "Lists"
            tip: "Show or hide the session lists"
            paths: '<path d="M4 4m0 2a2 2 0 0 1 2 -2h12a2 2 0 0 1 2 2v12a2 2 0 0 1 -2 2h-12a2 2 0 0 1 -2 -2z"/><path d="M9 4l0 16"/>'
            onClicked: root.runCommand("layout.toggleLists")
        }

        Column {
            id: heading

            objectName: "terminalHeading"

            anchors.left: parent.left
            anchors.leftMargin: head.headingX
            anchors.right: pullMark.visible ? pullMark.left : inputLabel.visible ? inputLabel.left : parent.right
            anchors.rightMargin: Roost.theme.panelPadding
            anchors.verticalCenter: parent.verticalCenter

            Text {
                objectName: "terminalTitle"
                width: parent.width
                textFormat: Text.PlainText
                text: root.headTitle
                font: Roost.theme.headingFont
                color: Roost.theme.text
                elide: Text.ElideRight
            }

            Text {
                objectName: "terminalMeta"
                width: parent.width
                visible: text !== ""
                textFormat: Text.PlainText
                text: root.headMeta
                font: Roost.theme.metaFont
                color: Roost.theme.textSecondary
                // The end of a path is the part that tells.
                elide: Text.ElideMiddle
            }
        }

        // The pull request of the branch, `#12 failing`; a click opens it.
        Text {
            id: pullMark

            objectName: "terminalPull"
            visible: root.pull !== null
            anchors.right: inputLabel.visible ? inputLabel.left : parent.right
            anchors.rightMargin: Roost.theme.panelPadding
            anchors.verticalCenter: parent.verticalCenter
            textFormat: Text.PlainText
            font: Roost.theme.metaFont
            color: root.pullColor
            text: root.pullText
            Accessible.name: "Pull request " + text

            TapHandler {
                onTapped: root.openPull()
            }
        }

        // "Input in terminal": a dot of `focus` and the words, 11 semibold, at the
        // right end of the head, only while the panel has the keyboard (its active
        // focus: where the keys go now; the ring of the card follows
        // `lastFocused` of the layout and stays while a popup has the
        // keyboard). It goes first when the head is too narrow: the title keeps
        // `titleMin`.
        Row {
            id: inputLabel

            objectName: "terminalFocusLabel"
            readonly property real titleMin: 80

            anchors.right: parent.right
            anchors.rightMargin: Roost.theme.panelPadding
            anchors.verticalCenter: parent.verticalCenter
            visible: root.activeFocus && implicitWidth + 2 * Roost.theme.panelPadding <= head.width - head.headingX - titleMin
            spacing: 6

            Rectangle {
                objectName: "focusLabelDot"
                anchors.verticalCenter: parent.verticalCenter
                width: 8
                height: 8
                radius: 4
                color: Roost.theme.focus
            }

            Text {
                objectName: "terminalFocusLabelText"
                textFormat: Text.PlainText
                font: Roost.theme.withWeight(Roost.theme.metaFont, Font.DemiBold)
                color: Roost.theme.focus
                text: "Input in terminal"
            }
        }
    }

    function runCommand(command) {
        if (Roost.commands !== null) {
            Roost.commands.runByPerson(command);
        }
    }

    // A quiet button of the head: no fill, `hoverBackground` under the mouse,
    // 34 high, `radiusControl`. Not FormButton of the shell: a plugin does not
    // import it, and it takes the focus. With `paths` it is a square with a
    // picture of Tabler Icons (THIRD_PARTY_LICENSES) instead of the word; the
    // word is still its name for the reader of the screen. The picture is an
    // SVG of strokes made here with the colour of the text, as the IconButton
    // of the settings window (QtQuick.Effects and QtQuick.Shapes, which would
    // tint a file, are not in the Linux package); `paths` is the inside of the
    // icon's 24 by 24 <svg>.
    component HeadButton: Button {
        id: control

        property string tip: ""
        property string paths: ""
        readonly property bool pictured: paths !== ""
        readonly property color textColor: control.hovered ? Roost.theme.text : Roost.theme.textSecondary
        readonly property string svg: '<svg xmlns="http://www.w3.org/2000/svg" width="24" height="24" viewBox="0 0 24 24" fill="none" stroke="rgb(' + Math.round(textColor.r * 255) + "," + Math.round(textColor.g * 255) + "," + Math.round(textColor.b * 255) + ')" stroke-opacity="' + textColor.a + '" stroke-width="2" stroke-linecap="round" stroke-linejoin="round">' + paths + "</svg>"

        implicitHeight: 34
        leftPadding: pictured ? 0 : 12
        rightPadding: pictured ? 0 : 12
        Accessible.name: text
        focusPolicy: Qt.NoFocus
        font: Roost.theme.rowFont
        ToolTip.visible: hovered && tip !== ""
        ToolTip.text: tip
        ToolTip.delay: 600

        contentItem: Item {
            implicitWidth: control.pictured ? 16 : label.implicitWidth
            implicitHeight: control.pictured ? 16 : label.implicitHeight

            Text {
                id: label

                anchors.fill: parent
                visible: !control.pictured
                text: control.text
                font: control.font
                elide: Text.ElideRight
                horizontalAlignment: Text.AlignHCenter
                verticalAlignment: Text.AlignVCenter
                color: control.textColor
            }

            Image {
                objectName: "buttonIcon"
                anchors.fill: parent
                visible: control.pictured
                source: control.pictured ? "data:image/svg+xml;utf8," + encodeURIComponent(control.svg) : ""
                sourceSize: Qt.size(16, 16)
                fillMode: Image.PreserveAspectFit
            }
        }

        background: Rectangle {
            implicitWidth: control.pictured ? 34 : 64
            radius: Roost.theme.radiusControl
            color: control.hovered || control.down ? Roost.theme.hoverBackground : "transparent"
        }
    }

    TerminalItem {
        id: terminal

        objectName: "terminal"
        anchors.top: head.bottom
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.leftMargin: Roost.theme.cornerInset
        anchors.rightMargin: Roost.theme.cornerInset
        // The cells are square: off the rounded corners of the card, where
        // the square lies inside the arc of radiusCard (and its line). The
        // head covers the top corners, so there is no inset under it. Not
        // anchored to the bottom: a card shorter than the head would give a
        // negative height.
        height: Math.max(0, root.height - head.height - Roost.theme.cornerInset)
        focus: true
        session: root.session
        // The family and size of settings.terminalFont, in every window.
        font: Roost.theme.terminalFont

        // Another panel that shows the same session took it over: this one
        // takes it back when it gets the focus or Enter.
        onActiveFocusChanged: {
            if (activeFocus && superseded) {
                takeBack();
            }
        }

        // Enter, on the main keys and on the keypad.
        function handleEnter(event) {
            if (superseded) {
                takeBack();
            } else if (status === "ended" || status === "failed") {
                reopen();
            } else {
                event.accepted = false;
            }
        }

        Keys.onReturnPressed: event => handleEnter(event)
        Keys.onEnterPressed: event => handleEnter(event)

        // The address of the link the pointer is over while the link
        // modifier is held: for OSC 8 the text shown may not be it. In the
        // bottom-left corner, as Ghostty's link preview, or in the top-left
        // one when it would cover the cell under the pointer.
        ToolTip {
            id: linkTip

            objectName: "linkTip"
            x: 0
            y: terminal.hoveredLinkCell.bottom > terminal.height - height ? 0 : terminal.height - height
            width: Math.min(implicitWidth, terminal.width)
            visible: terminal.hoveredLink !== ""
            text: terminal.hoveredLink
            delay: 600
            font: Roost.theme.metaFont

            contentItem: Text {
                text: linkTip.text
                font: linkTip.font
                color: Roost.theme.text
                wrapMode: Text.WrapAnywhere
            }

            background: Rectangle {
                color: Roost.theme.surface
                border.color: Roost.theme.line
                border.width: 1
                radius: Roost.theme.radiusSmall
            }
        }

        onStatusChanged: {
            if (root.reopenWanted && status === "ended") {
                root.reopenWanted = false;
                reopen();
            }
        }
    }

    Timer {
        id: reopenTimer

        interval: root.reopenWaitMs
        onTriggered: root.reopenWanted = false
    }

    Label {
        objectName: "terminalStatus"
        anchors.top: head.bottom
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        anchors.margins: 12
        visible: text !== ""
        // A failure is in the colour of the error, the rest waits for the
        // user. The words carry the meaning too.
        color: terminal.status === "failed" && !terminal.superseded ? Roost.theme.error : Roost.theme.textMuted
        wrapMode: Text.Wrap
        horizontalAlignment: Text.AlignHCenter
        verticalAlignment: Text.AlignVCenter
        text: {
            if (terminal.superseded) {
                return "Shown in another panel.";
            }
            switch (terminal.status) {
            case "none":
                // A session is chosen but the item has no size yet, so it has
                // not started opening.
                return root.session ? "" : "No session. Choose one in the list.";
            case "opening":
                return root.session ? "Opening " + root.session.agent + "/" + root.session.id + "…" : "";
            case "ended":
                return "Session ended: " + terminal.statusMessage + ". Press Enter to reopen.";
            case "failed":
                return "Could not open the session: " + terminal.statusMessage + ". Press Enter to try again.";
            default:
                return "";
            }
        }
        // The end of the session and the failure to open it are heard when
        // they appear: the keyboard is in the terminal, not on this text. A
        // panel that is made for a session that has ended or failed (a new
        // split, a move) says nothing: it is not news.
        property bool announcing: false

        Component.onCompleted: announcing = true
        onTextChanged: shown => {
            if (announcing && shown !== "" && !terminal.superseded) {
                if (terminal.status === "failed") {
                    Accessible.announce(shown, Accessible.Assertive);
                } else if (terminal.status === "ended") {
                    Accessible.announce(shown, Accessible.Polite);
                }
            }
        }
    }
}
