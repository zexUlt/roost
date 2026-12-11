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

    // The least size of the panel: the head with its title (as wide as the
    // list) and the empty state under it, three lines of the status text (it
    // wraps by words and elides what does not fit, so the width is not paid
    // for; #688, #698). The window reads them (PanelSlot.qml).
    readonly property real minimumWidth: Math.max(200, head.headingX + head.titleMin + Roost.theme.panelPadding)
    readonly property real minimumHeight: head.height + 24 + 3 * statusMetrics.lineSpacing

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
    property string mockState: ""
    onMockStateChanged: {
        if (mockState === "confirm") {
            const dlg = Qt.createQmlObject('import Roost.Shell\nConfirmDialog { title: "Close the shell?"; text: "The running program ends."; confirmText: "Close"; destructive: true }', root, "mockDialog");
            dlg.open();
        }
    }
    readonly property string headTitle: {
        if (mockState === "dock") {
            return "zsh \u2014 ~/roost/src";
        }
        if (mockState === "chat") {
            return "fix flaky layout test";
        }
        if (mockState !== "") {
            return "zsh";
        }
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
        if (mockState === "chat") {
            return "working \u00b7 chat";
        }
        if (mockState === "dock") {
            return "";
        }
        if (mockState !== "") {
            return "~/roost/src";
        }
        if (!session || !info) {
            return "";
        }
        return oneLine([stateWord(info.state), info.cwd].filter(part => part).join(" · "));
    }

    // The pull requests of the shown session, from the document of the plugin
    // `pulls` ({"<agent>/<id>": [{number, repo, title, state, draft, url, checks,
    // review, status}]}); empty without a session, without that plugin or while the
    // session has none.
    property var pulls: ({})
    // The line `problem` of that document: gh is missing or not logged in.
    property string pullsProblem: ""
    readonly property var sessionPulls: session ? (pulls[session.agent + "/" + session.id] ?? []) : []

    // The popup of the list, PullsPopup of the QML module RoostPulls (the
    // plugin `pulls`); null while that plugin is off, and then the button is
    // not there. It hangs under the button of the head.
    property var pullsPopup: null

    function readPulls() {
        Roost.store.get("pulls", (error, result) => {
            root.pulls = error ? {} : (result.document.pulls ?? {});
            root.pullsProblem = error ? "" : (result.document.problem ?? "");
        });
    }

    function makePullsPopup() {
        try {
            const popup = Qt.createQmlObject("import RoostPulls\nPullsPopup {}", pullsButton, "PullsPopup");
            popup.pulls = Qt.binding(() => root.sessionPulls);
            popup.problem = Qt.binding(() => root.pullsProblem);
            popup.maxWidth = Qt.binding(() => root.width - 32);
            pullsPopup = popup;
        } catch (error) {
            // The plugin `pulls` being off is a normal state, not a warning.
            console.info("terminal: no pull requests popup: " + error);
        }
    }

    // The command pulls.show: the list of the pull requests of the shown
    // session; nothing without any.
    function showPulls() {
        if (pullsPopup !== null && pullsPopup.count > 0 && !pullsPopup.visible) {
            pullsPopup.open();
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
                root.pullsProblem = document.problem ?? "";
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
            Roost.commands.registerCommand("pulls.show", () => showPulls());
        }
        makePullsPopup();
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
        // Mock: the dock has a head of one line, a tab has none (the tab carries the title).
        visible: root.mockState !== "tabbed"
        height: root.mockState === "dock" ? 36 : root.mockState === "tabbed" ? 0 : Math.max(76, heading.implicitHeight + 2 * Roost.theme.panelPadding)
        // Where the title starts: the panel padding, no button before it.
        readonly property real headingX: 20
        // Room for the title, which elides.
        readonly property real titleMin: 80

        Column {
            id: heading

            objectName: "terminalHeading"

            anchors.left: parent.left
            anchors.leftMargin: head.headingX
            anchors.right: pullsButton.visible ? pullsButton.left : parent.right
            anchors.rightMargin: Roost.theme.panelPadding
            anchors.verticalCenter: parent.verticalCenter

            Text {
                objectName: "terminalTitle"
                width: parent.width
                textFormat: Text.PlainText
                text: root.headTitle
                font: root.mockState === "dock" ? Roost.theme.rowFont : Roost.theme.headingFont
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

        // The pull requests of the session: `7 · 1 failing` in the colour of
        // the worst state, in the compact form (`7 ✗`) when the head is too
        // narrow for the title and the words. It opens the list (PullsPopup)
        // below it, and is not there while the session has no pull request.
        // Tabler Icons, icons/outline/git-pull-request.svg.
        HeadButton {
            id: pullsButton

            objectName: "pullsButton"
            readonly property var popup: root.pullsPopup
            readonly property var worst: popup ? popup.worst : null
            readonly property string full: popup ? popup.count + (worst ? " \u00b7 " + worst.count + " " + worst.word : "") : ""
            readonly property string compact: popup ? popup.count + (worst ? " " + popup.worstGlyph : "") : ""
            // Room for the title (titleMin), the icon and the full words.
            readonly property bool narrow: head.width - head.headingX - head.titleMin - 3 * Roost.theme.panelPadding < 16 + 6 + fullMetrics.width + 20

            anchors.right: parent.right
            anchors.rightMargin: Roost.theme.panelPadding
            anchors.verticalCenter: parent.verticalCenter
            visible: popup !== null && popup.count > 0
            text: "Pull requests"
            caption: narrow ? compact : full
            accent: worst ? popup.worstColor : "transparent"
            tip: "Show the pull requests of the session"
            Accessible.name: "Pull requests: " + full
            paths: '<path d="M6 18m-2 0a2 2 0 1 0 4 0a2 2 0 1 0 -4 0"/><path d="M6 6m-2 0a2 2 0 1 0 4 0a2 2 0 1 0 -4 0"/><path d="M18 18m-2 0a2 2 0 1 0 4 0a2 2 0 1 0 -4 0"/><path d="M6 8l0 8"/><path d="M11 6h5a2 2 0 0 1 2 2v8"/><path d="M14 9l-3 -3l3 -3"/>'
            onClicked: root.showPulls()

            TextMetrics {
                id: fullMetrics

                font: Roost.theme.rowFont
                text: pullsButton.full
            }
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
        // Words after the icon, and the colour they and the icon have instead
        // of the grey ones (transparent: none).
        property string caption: ""
        property color accent: "transparent"
        readonly property bool pictured: paths !== ""
        readonly property color textColor: accent.a > 0 ? accent : control.hovered ? Roost.theme.text : Roost.theme.textSecondary
        readonly property string svg: '<svg xmlns="http://www.w3.org/2000/svg" width="24" height="24" viewBox="0 0 24 24" fill="none" stroke="rgb(' + Math.round(textColor.r * 255) + "," + Math.round(textColor.g * 255) + "," + Math.round(textColor.b * 255) + ')" stroke-opacity="' + textColor.a + '" stroke-width="2" stroke-linecap="round" stroke-linejoin="round">' + paths + "</svg>"

        implicitHeight: 34
        leftPadding: pictured && caption === "" ? 0 : 10
        rightPadding: pictured && caption === "" ? 0 : 10
        Accessible.name: text
        focusPolicy: Qt.NoFocus
        font: Roost.theme.rowFont
        ToolTip.visible: hovered && tip !== ""
        ToolTip.text: tip
        ToolTip.delay: 600

        contentItem: Item {
            implicitWidth: control.pictured ? 16 + (control.caption === "" ? 0 : 6 + captionLabel.implicitWidth) : label.implicitWidth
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
                anchors.left: parent.left
                anchors.verticalCenter: parent.verticalCenter
                width: 16
                height: 16
                visible: control.pictured
                source: control.pictured ? "data:image/svg+xml;utf8," + encodeURIComponent(control.svg) : ""
                sourceSize: Qt.size(16, 16)
                fillMode: Image.PreserveAspectFit
            }

            Text {
                id: captionLabel

                objectName: "buttonCaption"
                anchors.left: parent.left
                anchors.leftMargin: 22
                anchors.verticalCenter: parent.verticalCenter
                visible: control.pictured && control.caption !== ""
                text: control.caption
                font: control.font
                color: control.textColor
            }
        }

        background: Rectangle {
            implicitWidth: control.pictured && control.caption === "" ? 34 : control.pictured ? 0 : 64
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
        anchors.leftMargin: head.headingX
        anchors.rightMargin: Roost.theme.cornerInset
        // The cells keep `cornerInset` off the edges of the card, so that the
        // focus ring over the edge does not cover them. The head sits at the
        // top, so there is no inset under it. Not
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
            // No gap to the window edge: the card reaches it, and a popup with
            // the default margin would be pushed off its corner.
            margins: 0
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

    FontMetrics {
        id: statusMetrics

        font: statusLabel.font
    }

    Label {
        id: statusLabel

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
        elide: Text.ElideRight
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

    // Mock: an icon of strokes (Tabler Icons) in the colour of the theme.
    component MockIcon: Image {
        id: icon

        property string paths
        property color tint: Roost.theme.textSecondary
        readonly property string svg: '<svg xmlns="http://www.w3.org/2000/svg" width="24" height="24" viewBox="0 0 24 24" fill="none" stroke="rgb(' + Math.round(tint.r * 255) + "," + Math.round(tint.g * 255) + "," + Math.round(tint.b * 255) + ')" stroke-width="2" stroke-linecap="round" stroke-linejoin="round">' + paths + "</svg>"

        width: 14
        height: 14
        source: "data:image/svg+xml;utf8," + encodeURIComponent(svg)
        sourceSize: Qt.size(28, 28)
    }

    // Mock: the dock head's buttons, hide and kill (VS Code: chevron and trash).
    Row {
        visible: root.mockState === "dock"
        anchors.right: head.right
        anchors.rightMargin: Roost.theme.panelPadding
        anchors.verticalCenter: head.verticalCenter
        spacing: 14

        MockIcon {
            objectName: "dockHide"
            paths: '<path d="M6 9l6 6l6 -6"/>'
        }

        MockIcon {
            objectName: "dockKill"
            paths: '<path d="M4 7l16 0"/><path d="M10 11l0 6"/><path d="M14 11l0 6"/><path d="M5 7l1 12a2 2 0 0 0 2 2h8a2 2 0 0 0 2 -2l1 -12"/><path d="M9 7v-3a1 1 0 0 1 1 -1h4a1 1 0 0 1 1 1v3"/>'
        }
    }

    // Mock: the hairline under the one-line head of the dock.
    Rectangle {
        visible: root.mockState === "dock"
        anchors.top: head.bottom
        width: parent.width
        height: 1
        color: Roost.theme.line
    }

    Rectangle {
        id: mockScreen

        objectName: "mockScreen"
        visible: root.mockState !== ""
        anchors.top: head.bottom
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        anchors.leftMargin: Roost.theme.cornerInset
        anchors.rightMargin: Roost.theme.cornerInset
        anchors.bottomMargin: Roost.theme.cornerInset
        color: Roost.theme.surface
        clip: true

        // The text of the shell: starts where the head's title does (head.headingX).
        Text {
            visible: root.mockState !== "chat"
            x: head.headingX - Roost.theme.cornerInset
            y: root.mockState === "tabbed" ? 8 : root.mockState === "dock" ? 6 : 0
            width: parent.width - x
            opacity: root.mockState === "exited" ? 0.55 : 1
            font: Roost.theme.terminalFont
            textFormat: Text.StyledText
            color: Roost.theme.text
            readonly property string prompt: "<font color='" + Roost.theme.stateWorking + "'>dchernozubov@mac</font> <font color='" + Roost.theme.accent + "'>~/roost/src</font> % "
            readonly property string dir: "<font color='" + Roost.theme.accent + "'>"
            text: root.mockState === "dock" ? prompt + "ctest -R layout<br>Test #12: layout_tabs_menu_test ....... Passed<br>Test #13: layout_edit_test ........... Passed<br>100% tests passed, 0 tests failed out of 2<br>" + prompt + "\u2588" : prompt + "ls -l<br>total 48<br>"
                + "drwxr-xr-x  14 dchernozubov  staff   448 Dec 11 10:02 " + dir + "core</font><br>"
                + "drwxr-xr-x   9 dchernozubov  staff   288 Dec 11 10:02 " + dir + "qml_api</font><br>"
                + "drwxr-xr-x  22 dchernozubov  staff   704 Dec 11 10:02 " + dir + "roost</font><br>"
                + "drwxr-xr-x  11 dchernozubov  staff   352 Dec 11 10:02 " + dir + "roostd</font><br>"
                + "-rw-r--r--   1 dchernozubov  staff  1204 Dec 11 10:02 CMakeLists.txt<br>"
                + prompt + (root.mockState === "exited" ? "false<br>" + prompt + "exit 1" : "\u2588")
        }

        // Mock: the chat of the agent session (does not exist yet).
        Item {
            objectName: "mockChat"
            visible: root.mockState === "chat"
            anchors.fill: parent
            anchors.leftMargin: head.headingX - Roost.theme.cornerInset
            anchors.rightMargin: 15

            Column {
                id: messages

                anchors.top: parent.top
                anchors.left: parent.left
                anchors.right: parent.right
                spacing: 14

                // A message of the user: a plate of `selectedBackground`, to the right.
                Rectangle {
                    objectName: "chatUserMessage"
                    anchors.right: parent.right
                    width: Math.min(parent.width * 0.85, userText.implicitWidth + 24)
                    height: userText.implicitHeight + 16
                    radius: Roost.theme.radiusControl
                    color: Roost.theme.selectedBackground

                    Text {
                        id: userText

                        anchors.fill: parent
                        anchors.margins: 8
                        anchors.leftMargin: 12
                        font: Roost.theme.uiFont
                        color: Roost.theme.text
                        wrapMode: Text.Wrap
                        text: "layout_tabs_menu_test is flaky in CI, find out why"
                    }
                }

                // The reply of the agent: no plate, a name above (metaFont, textSecondary).
                Column {
                    objectName: "chatAgentMessage"
                    width: parent.width
                    spacing: 6

                    Text {
                        font: Roost.theme.metaFont
                        color: Roost.theme.textSecondary
                        text: "Claude"
                    }

                    Text {
                        width: parent.width
                        font: Roost.theme.uiFont
                        color: Roost.theme.text
                        wrapMode: Text.Wrap
                        textFormat: Text.StyledText
                        text: "The test reads the geometry right after the click. Wait for the frame first:"
                    }

                    Rectangle {
                        objectName: "chatCodeBlock"
                        width: parent.width
                        height: code.implicitHeight + 16
                        radius: Roost.theme.radiusControl
                        color: Roost.theme.controlBackground
                        border.width: 1
                        border.color: Roost.theme.line

                        Text {
                            id: code

                            anchors.fill: parent
                            anchors.margins: 8
                            anchors.leftMargin: 12
                            font: Roost.theme.terminalFont
                            color: Roost.theme.text
                            text: "QTRY_VERIFY_WITH_TIMEOUT(placed(), TIMEOUT_MS);\nQTest::mouseClick(Window(), Qt::LeftButton);"
                        }
                    }
                }

                // A tool call: a card with a line and its output folded (`line`, radiusControl).
                Rectangle {
                    objectName: "chatToolCard"
                    width: parent.width
                    height: toolRow.implicitHeight + 16
                    radius: Roost.theme.radiusControl
                    color: Roost.theme.surface
                    border.width: 1
                    border.color: Roost.theme.line

                    Row {
                        id: toolRow

                        anchors.verticalCenter: parent.verticalCenter
                        anchors.left: parent.left
                        anchors.leftMargin: 12
                        spacing: 8

                        MockIcon {
                            anchors.verticalCenter: parent.verticalCenter
                            paths: '<path d="M5 7l5 5l-5 5"/><path d="M12 19l7 0"/>'
                        }

                        Text {
                            font: Roost.theme.terminalFont
                            color: Roost.theme.text
                            text: "Bash: ctest -R layout"
                        }

                        Text {
                            font: Roost.theme.metaFont
                            color: Roost.theme.stateWorking
                            text: "passed"
                        }
                    }

                    Row {
                        anchors.verticalCenter: parent.verticalCenter
                        anchors.right: parent.right
                        anchors.rightMargin: 12
                        spacing: 4

                        Text {
                            font: Roost.theme.metaFont
                            color: Roost.theme.textSecondary
                            text: "Output"
                        }

                        MockIcon {
                            anchors.verticalCenter: parent.verticalCenter
                            paths: '<path d="M9 6l6 6l-6 6"/>'
                        }
                    }
                }
            }

            // The input: a field (`inputBackground`, `line`) and Send (primary).
            Rectangle {
                objectName: "chatInput"
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.bottom: parent.bottom
                anchors.bottomMargin: 10
                height: 64
                radius: Roost.theme.radiusControl
                color: Roost.theme.inputBackground
                border.width: 1
                border.color: Roost.theme.line

                Text {
                    anchors.left: parent.left
                    anchors.top: parent.top
                    anchors.margins: 12
                    font: Roost.theme.uiFont
                    color: Roost.theme.textMuted
                    text: "Message the agent\u2026"
                }

                // Drawn as the primary FormButton (a plugin does not import it).
                Rectangle {
                    objectName: "chatSend"
                    anchors.right: parent.right
                    anchors.bottom: parent.bottom
                    anchors.margins: 8
                    width: 64
                    height: 28
                    radius: Roost.theme.radiusControl
                    color: Roost.theme.primary

                    Text {
                        anchors.centerIn: parent
                        font: Roost.theme.rowFont
                        color: Roost.theme.primaryText
                        text: "Send"
                    }
                }
            }
        }

        // The exit banner: the look of the connection banner (refusal).
        Rectangle {
            objectName: "mockExitBanner"
            visible: root.mockState === "exited"
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.bottom: parent.bottom
            anchors.leftMargin: -Roost.theme.cornerInset
            anchors.rightMargin: -Roost.theme.cornerInset
            anchors.bottomMargin: -Roost.theme.cornerInset
            height: bannerText.implicitHeight + 16
            color: Roost.theme.bannerRefusedBackground

            Rectangle {
                anchors.top: parent.top
                width: parent.width
                height: 1
                color: Roost.theme.line
            }

            Text {
                id: bannerText

                anchors.left: parent.left
                anchors.right: parent.right
                anchors.verticalCenter: parent.verticalCenter
                anchors.leftMargin: 20
                anchors.rightMargin: 20
                font: Roost.theme.rowFont
                color: Roost.theme.error
                elide: Text.ElideRight
                text: "Shell exited with code 1. Press Enter to start a new shell."
            }
        }
    }
}
