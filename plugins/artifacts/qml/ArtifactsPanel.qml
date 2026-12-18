import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Roost.Api
import RoostArtifacts

// The files a session produced (design.md §6, "Панель artifacts.view"): the
// list on the left, newest first, and the viewer of the chosen one on the
// right. The panel shows the session of its input `session`, a SessionRef
// {agent, id}; it opens the list with `<agent>.files.open {session}` while it
// is in the layout and connected, follows `<agent>.files.<id>.changed`, and
// closes the list with `<agent>.files.close` when the session changes or the
// panel goes (the loader sets `unloading`).
//
// The viewer is chosen by the extension: an image (png, jpg, jpeg, gif, svg)
// with zoom and pan, Markdown rendered, txt, log, json and csv as read-only
// monospace text, anything else (html, pdf) only offers the default app. The
// keys are commands of the plugin (`when: artifacts.view`): artifacts.zoomIn,
// zoomOut, fit, actualSize, openExternal, reveal.
FocusScope {
    id: root

    objectName: "artifactsPanel"
    focus: true

    // Set by the loader before Component.onCompleted.
    property string pluginId
    // Set by the loader before it destroys the panel: the list is closed while
    // its commands have an owner.
    property bool unloading: false

    // A SessionRef, {agent, id}, or null; the input of the panel.
    property var session: null

    readonly property int maxTextBytes: 256 * 1024
    readonly property var imageExtensions: ["png", "jpg", "jpeg", "gif", "svg"]
    readonly property var markdownExtensions: ["md", "markdown"]
    readonly property var textExtensions: ["txt", "log", "json", "csv"]

    // The files of the session, newest first: {path, name, dir, mtime, time,
    // plan}; `rawFiles` is the list as the backend sent it ({path, mtime,
    // size, kind?: "plan" or "job", jobPath?}), kept to be shown again when
    // the cwd changes.
    property var files: []
    property var rawFiles: []
    // The backend has answered the open of the session (or sent a change):
    // until then the empty list is not an answer, and no empty text is shown.
    property bool loaded: false
    property string openError: ""
    property string selectedPath: ""
    // applyFiles is replacing the list.
    property bool applying: false

    readonly property var selected: {
        for (const file of files) {
            if (file.path === selectedPath) {
                return file;
            }
        }
        return null;
    }

    // "image", "markdown", "text" or "external" (no view in the window), ""
    // without a file.
    readonly property string viewerKind: selected === null ? "" : kindOf(selected.path)

    // The text of a text or Markdown file, and what is to be said of it.
    property string viewText: ""
    property string viewNote: ""

    // The scale of the image on screen: Fit only scales a large picture down.
    property bool fitMode: true
    property real zoom: 1
    readonly property real imageScale: imageView.scaleNow
    readonly property real minZoom: 0.05
    readonly property real maxZoom: 16

    // {agent, id} that is open at the backend, or null.
    property var openedRef: null
    // An open whose close could not be sent (the window was not connected).
    property var staleRef: null
    property var subscriptions: []
    // Counts opens: an answer of an earlier one is dropped.
    property int epoch: 0
    // The cwd of the session, to show the folders of the files relative to it.
    property string cwd: ""

    readonly property bool wanted: !unloading && session !== null && session !== undefined && String(session.agent) !== "" && String(session.id) !== "" && Roost.connected && Roost.commands !== null && Roost.bus !== null

    // The header of the layout (PanelHeader): "Files" and the session.
    readonly property string panelTitle: "Files"
    readonly property string panelSubtitle: sessionTitle
    // The title of the shown session in Roost.sessions, "" when not listed.
    property string sessionTitle: ""

    readonly property real minimumWidth: 2 * Roost.theme.panelPadding + Math.ceil(36 * metrics.averageCharacterWidth)
    readonly property real minimumHeight: 2 * Roost.theme.panelPadding + Math.ceil(10 * metrics.lineSpacing)

    function extensionOf(path) {
        const name = path.slice(path.lastIndexOf("/") + 1);
        const dot = name.lastIndexOf(".");
        return dot < 0 ? "" : name.slice(dot + 1).toLowerCase();
    }

    function kindOf(path) {
        const extension = extensionOf(path);
        if (imageExtensions.indexOf(extension) >= 0) {
            return "image";
        }
        if (markdownExtensions.indexOf(extension) >= 0) {
            return "markdown";
        }
        return textExtensions.indexOf(extension) >= 0 ? "text" : "external";
    }

    function fileUrl(path) {
        return "file://" + path.split("/").map(part => encodeURIComponent(part)).join("/");
    }

    function directoryOf(path) {
        return path.slice(0, Math.max(0, path.lastIndexOf("/")));
    }

    // A link of a markdown file: one with a scheme (or an anchor) as it is, a
    // relative one lies beside the file, as the pictures do (`baseUrl`).
    function linkUrl(link) {
        if (/^([a-zA-Z][a-zA-Z0-9+.-]*:|#)/.test(link) || selected === null) {
            return link;
        }
        return fileUrl(directoryOf(selected.path)) + "/" + link;
    }

    // The folder of a file as the list shows it: relative to the cwd of the
    // session, "" for the cwd itself, the home as "~" outside it (a plan lies
    // in ~/.claude/plans). The backend sends canonical paths, so the cwd is
    // taken canonical too. A file of the job folder of the session (`jobPath`,
    // its path inside the folder) is under "job": the folder lies in
    // ~/.claude/jobs/<id>, a long path that tells nothing.
    function shownDirectory(path, jobPath) {
        if (jobPath) {
            const sub = directoryOf(jobPath);
            return sub === "" ? "job" : "job/" + sub;
        }
        const directory = directoryOf(path);
        if (cwd !== "" && directory === cwd) {
            return "";
        }
        if (cwd !== "" && directory.startsWith(cwd + "/")) {
            return directory.slice(cwd.length + 1);
        }
        const home = ArtifactFiles.homePath();
        if (home !== "" && home !== "/" && (directory === home || directory.startsWith(home + "/"))) {
            return "~" + directory.slice(home.length);
        }
        return directory;
    }

    function shownTime(mtime) {
        const when = new Date(mtime);
        const today = new Date();
        const sameDay = when.getFullYear() === today.getFullYear() && when.getMonth() === today.getMonth() && when.getDate() === today.getDate();
        return Qt.formatDateTime(when, sameDay ? "HH:mm" : "d MMM HH:mm");
    }

    // `list` is the `files` of the answer or of the event: [{path, mtime,
    // size, kind?, jobPath?}] (`kind` is "plan" or "job"; `jobPath` only with "job").
    function applyFiles(list) {
        rawFiles = list ?? [];
        const entries = [];
        for (const file of (list ?? [])) {
            const path = String(file.path);
            entries.push({
                "path": path,
                "name": path.slice(path.lastIndexOf("/") + 1),
                "dir": shownDirectory(path, file.jobPath ? String(file.jobPath) : ""),
                "mtime": Number(file.mtime),
                "size": Number(file.size ?? 0),
                "time": shownTime(Number(file.mtime)),
                "plan": file.kind === "plan"
            });
        }
        entries.sort((a, b) => b.mtime - a.mtime);
        const keep = selectedPath;
        // The list moves its own current row when the model is replaced; the
        // choice is the path, and the row follows it.
        applying = true;
        files = entries;
        if (!entries.some(entry => entry.path === keep)) {
            selectedPath = entries.length > 0 ? entries[0].path : "";
        }
        fileList.currentIndex = entries.findIndex(entry => entry.path === selectedPath);
        applying = false;
    }

    function sameRef(a, b) {
        return a !== null && b !== null && a.agent === b.agent && a.id === b.id;
    }

    function errorText(error) {
        return String(error?.message ?? error);
    }

    // Opens or closes the session so that it matches what is wanted now.
    function sync() {
        const want = wanted && session ? {
            "agent": String(session.agent),
            "id": String(session.id)
        } : null;
        if (openedRef !== null && !sameRef(openedRef, want)) {
            closeSession();
        }
        if (staleRef !== null && Roost.connected && Roost.commands !== null) {
            // The backend may still count the opens of this window from
            // before the reconnect.
            runClose(staleRef);
            staleRef = null;
        }
        if (want !== null && openedRef === null) {
            openSession(want);
        }
    }

    onWantedChanged: sync()
    onSessionChanged: {
        refreshCwd();
        sync();
    }

    function openSession(ref) {
        const mine = ++epoch;
        openedRef = ref;
        openError = "";
        loaded = false;
        try {
            // Subscribed before `open`: a change that comes meanwhile is kept.
            subscriptions.push(Roost.bus.subscribe(ref.agent + ".files." + ref.id + ".changed", root, (name, payload) => {
                if (mine === epoch) {
                    loaded = true;
                    applyFiles(payload?.files);
                }
            }));
            subscriptions.push(Roost.bus.subscribe("session.adapterStarted", root, (name, payload) => {
                if (mine === epoch && (payload?.agents ?? []).indexOf(ref.agent) >= 0) {
                    closeSession();
                    sync();
                }
            }));
        } catch (error) {
            openError = String(error);
            loaded = true;
            return;
        }
        Roost.commands.run(ref.agent + ".files.open", {
            "session": ref.id
        }, (error, result) => {
            if (mine !== epoch) {
                return;
            }
            if (error) {
                openError = /^no plugin has command .*\.files\.open$/.test(errorText(error)) ? "This agent has no files." : "Files could not be read: " + errorText(error);
                loaded = true;
            } else {
                loaded = true;
                applyFiles(result?.files);
            }
        });
    }

    function closeSession() {
        const ref = openedRef;
        epoch++;
        for (const id of subscriptions) {
            Roost.bus.unsubscribe(id);
        }
        subscriptions = [];
        openedRef = null;
        files = [];
        rawFiles = [];
        loaded = false;
        openError = "";
        selectedPath = "";
        if (ref === null) {
            return;
        }
        if (Roost.connected && Roost.commands !== null) {
            runClose(ref);
        } else {
            staleRef = ref;
        }
    }

    // `close` whose failure nobody needs: the session is gone either way.
    function runClose(ref) {
        Roost.commands.run(ref.agent + ".files.close", {
            "session": ref.id
        }, () => {});
    }

    Component.onDestruction: {
        if (openedRef !== null) {
            closeSession();
        }
    }

    // The cwd of the shown session in Roost.sessions (roles: agent, id, title,
    // cwd, state), "" when it is not listed or the window has no API.
    function refreshCwd() {
        let found = "";
        let foundTitle = "";
        if (session && Roost.sessions !== null) {
            const count = Roost.sessions.rowCount();
            for (let row = 0; row < count; ++row) {
                const at = Roost.sessions.index(row, 0);
                if (Roost.sessions.data(at, Qt.UserRole) === session.agent && Roost.sessions.data(at, Qt.UserRole + 1) === session.id) {
                    foundTitle = String(Roost.sessions.data(at, Qt.UserRole + 2) ?? "");
                    found = ArtifactFiles.canonicalPath(String(Roost.sessions.data(at, Qt.UserRole + 3) ?? ""));
                    break;
                }
            }
        }
        sessionTitle = foundTitle;
        if (found !== cwd) {
            cwd = found;
            // The folders are shown relative to the cwd.
            applyFiles(rawFiles);
        }
    }

    Connections {
        target: Roost.sessions

        function onModelReset() {
            root.refreshCwd();
        }
        function onRowsInserted() {
            root.refreshCwd();
        }
        function onDataChanged() {
            root.refreshCwd();
        }
    }

    Connections {
        target: Roost

        function onConnectedChanged() {
            // A window that comes back opens anew: the list was closed (or
            // left stale) when the connection went.
            if (Roost.connected && root.openedRef !== null) {
                root.closeSession();
            }
            root.sync();
        }
    }

    // What the viewer shows changes with the file or its content.
    readonly property string viewKey: selected === null ? "" : selected.path + "|" + selected.mtime + "|" + selected.size
    onViewKeyChanged: {
        fitMode = true;
        zoom = 1;
        viewText = "";
        viewNote = "";
        if (selected === null || (viewerKind !== "text" && viewerKind !== "markdown")) {
            return;
        }
        const read = ArtifactFiles.readText(selected.path, maxTextBytes);
        if (read.error !== "") {
            viewNote = "The file could not be read: " + read.error;
            return;
        }
        viewText = read.text;
        viewNote = read.truncated ? "Shown: the first " + (maxTextBytes / 1024) + " KiB." : "";
    }

    function setZoom(value) {
        if (viewerKind !== "image") {
            return;
        }
        const view = imageView;
        const fractionX = view.contentWidth > 0 ? (view.contentX + view.width / 2) / view.contentWidth : 0.5;
        const fractionY = view.contentHeight > 0 ? (view.contentY + view.height / 2) / view.contentHeight : 0.5;
        zoom = Math.max(minZoom, Math.min(maxZoom, value));
        fitMode = false;
        // The centre of the view stays where it was.
        view.contentX = Math.max(0, Math.min(view.contentWidth - view.width, fractionX * view.contentWidth - view.width / 2));
        view.contentY = Math.max(0, Math.min(view.contentHeight - view.height, fractionY * view.contentHeight - view.height / 2));
    }

    function zoomBy(factor) {
        setZoom(imageView.scaleNow * factor);
    }

    function openExternal() {
        if (selected !== null) {
            Qt.openUrlExternally(fileUrl(selected.path));
        }
    }

    // Shows the file in the file manager. Only the folder is opened, on macOS
    // too: the file is not selected in it.
    function reveal() {
        if (selected !== null) {
            Qt.openUrlExternally(fileUrl(directoryOf(selected.path)));
        }
    }

    Component.onCompleted: {
        if (Roost.commands !== null) {
            // The keys of the panel (`when: artifacts.view`) run these; they
            // do nothing, and write nothing, when there is nothing to act on.
            Roost.commands.registerCommand("artifacts.openExternal", () => {
                root.openExternal();
                return null;
            });
            Roost.commands.registerCommand("artifacts.reveal", () => {
                root.reveal();
                return null;
            });
            Roost.commands.registerCommand("artifacts.zoomIn", () => {
                root.zoomBy(1.25);
                return null;
            });
            Roost.commands.registerCommand("artifacts.zoomOut", () => {
                root.zoomBy(1 / 1.25);
                return null;
            });
            Roost.commands.registerCommand("artifacts.fit", () => {
                root.fitMode = true;
                return null;
            });
            Roost.commands.registerCommand("artifacts.actualSize", () => {
                root.setZoom(1);
                return null;
            });
        }
        refreshCwd();
        sync();
    }

    FontMetrics {
        id: metrics

        font: Roost.theme.rowFont
    }

    // The title of the empty state.
    readonly property string emptyText: !session ? "No session" : openError !== "" ? openError : "No files yet"

    Item {
        id: empty

        objectName: "artifactsEmpty"
        anchors.fill: parent
        visible: root.files.length === 0 && (root.loaded || !root.session)

        Column {
            anchors.centerIn: parent
            width: Math.min(parent.width - 2 * Roost.theme.panelPadding, 360)
            spacing: Roost.theme.spaceSmall

            Label {
                objectName: "artifactsEmptyTitle"
                width: parent.width
                horizontalAlignment: Text.AlignHCenter
                wrapMode: Text.Wrap
                font: Roost.theme.headingFont
                color: Roost.theme.textStrong
                text: root.emptyText
            }

            Label {
                objectName: "artifactsEmptyHint"
                width: parent.width
                horizontalAlignment: Text.AlignHCenter
                wrapMode: Text.Wrap
                visible: root.session && root.openError === ""
                font: Roost.theme.metaFont
                color: Roost.theme.textSecondary
                text: "Images, documents and other files that the session writes in its working directory appear here."
            }
        }
    }

    RowLayout {
        id: content

        objectName: "artifactsContent"
        anchors.fill: parent
        visible: root.files.length > 0
        spacing: 0

        ListView {
            id: fileList

            objectName: "artifactsList"
            Layout.preferredWidth: Math.round(Math.min(320, Math.max(200, root.width * 0.35)))
            Layout.fillHeight: true
            focus: true
            clip: true
            model: root.files
            currentIndex: -1
            keyNavigationEnabled: true
            activeFocusOnTab: true
            boundsBehavior: Flickable.StopAtBounds
            Accessible.role: Accessible.List
            Accessible.name: "Files of the session"

            onCurrentIndexChanged: {
                if (!root.applying && currentIndex >= 0 && currentIndex < root.files.length) {
                    root.selectedPath = root.files[currentIndex].path;
                }
            }

            ScrollBar.vertical: ScrollBar {}

            delegate: Rectangle {
                id: row

                required property var modelData
                required property int index
                readonly property bool current: ListView.isCurrentItem

                objectName: "artifactsRow"
                width: ListView.view.width
                height: Math.max(Roost.theme.rowHeight, Math.ceil(nameLabel.implicitHeight + detailLabel.implicitHeight + 2 * Roost.theme.spaceSmall))
                color: current ? Roost.theme.selectedBackground : rowMouse.containsMouse ? Roost.theme.hoverBackground : "transparent"
                Accessible.role: Accessible.ListItem
                Accessible.name: modelData.name + (modelData.plan ? ", plan" : "") + (modelData.dir === "" ? "" : ", " + modelData.dir) + ", " + modelData.time
                Accessible.selected: current

                MouseArea {
                    id: rowMouse

                    anchors.fill: parent
                    hoverEnabled: true
                    onClicked: {
                        fileList.currentIndex = row.index;
                        fileList.forceActiveFocus();
                    }
                }

                RowLayout {
                    anchors.fill: parent
                    anchors.leftMargin: Roost.theme.panelPadding
                    anchors.rightMargin: Roost.theme.panelPadding
                    spacing: Roost.theme.spaceSmall

                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 0

                        Label {
                            id: nameLabel

                            objectName: "artifactsName"
                            Layout.fillWidth: true
                            elide: Text.ElideMiddle
                            font: Roost.theme.rowFont
                            color: Roost.theme.textStrong
                            text: row.modelData.name
                        }

                        Label {
                            id: detailLabel

                            objectName: "artifactsDetail"
                            Layout.fillWidth: true
                            elide: Text.ElideMiddle
                            font: Roost.theme.metaFont
                            color: Roost.theme.textSecondary
                            text: row.modelData.dir === "" ? row.modelData.time : row.modelData.dir + " · " + row.modelData.time
                        }
                    }

                    Rectangle {
                        objectName: "artifactsPlanBadge"
                        visible: row.modelData.plan
                        Layout.alignment: Qt.AlignVCenter
                        implicitWidth: badgeLabel.implicitWidth + 2 * Roost.theme.spaceSmall
                        implicitHeight: badgeLabel.implicitHeight + 2
                        radius: Roost.theme.radiusSmall
                        // On the selected row the tint is lost in the row's fill.
                        color: row.current ? Roost.theme.primary : Roost.theme.accentTint

                        Label {
                            id: badgeLabel

                            anchors.centerIn: parent
                            font: Roost.theme.smallFont
                            color: row.current ? Roost.theme.primaryText : Roost.theme.accent
                            text: "plan"
                        }
                    }
                }
            }
        }

        Rectangle {
            Layout.preferredWidth: 1
            Layout.fillHeight: true
            color: Roost.theme.line
        }

        ColumnLayout {
            id: viewer

            objectName: "artifactsViewer"
            Layout.fillWidth: true
            Layout.fillHeight: true
            spacing: 0

            RowLayout {
                id: viewerHead

                objectName: "artifactsViewerHead"
                Layout.fillWidth: true
                Layout.margins: Roost.theme.spaceSmall
                Layout.leftMargin: Roost.theme.panelPadding
                Layout.rightMargin: Roost.theme.space
                spacing: Roost.theme.spaceSmall

                Label {
                    objectName: "artifactsViewerTitle"
                    Layout.fillWidth: true
                    elide: Text.ElideMiddle
                    font: Roost.theme.headingFont
                    color: Roost.theme.textStrong
                    text: root.selected === null ? "" : root.selected.name
                }

                RoostButton {
                    objectName: "artifactsFit"
                    visible: root.viewerKind === "image"
                    variant: "quiet"
                    text: "Fit"
                    onClicked: root.fitMode = true
                }

                RoostButton {
                    objectName: "artifactsActualSize"
                    visible: root.viewerKind === "image"
                    variant: "quiet"
                    text: "100%"
                    onClicked: root.setZoom(1)
                }

                RoostButton {
                    objectName: "artifactsOpen"
                    variant: root.viewerKind === "external" ? "primary" : "normal"
                    text: "Open"
                    onClicked: root.openExternal()
                }

                RoostButton {
                    objectName: "artifactsReveal"
                    text: "Show in folder"
                    onClicked: root.reveal()
                }
            }

            Rectangle {
                Layout.fillWidth: true
                Layout.preferredHeight: 1
                color: Roost.theme.line
            }

            Label {
                objectName: "artifactsNote"
                Layout.fillWidth: true
                Layout.margins: Roost.theme.spaceSmall
                visible: root.viewNote !== ""
                wrapMode: Text.Wrap
                font: Roost.theme.metaFont
                color: Roost.theme.textSecondary
                text: root.viewNote
            }

            Item {
                Layout.fillWidth: true
                Layout.fillHeight: true

                // Without a view in the window (html, pdf).
                Label {
                    objectName: "artifactsExternal"
                    anchors.centerIn: parent
                    width: Math.min(parent.width - 2 * Roost.theme.panelPadding, 360)
                    visible: root.viewerKind === "external"
                    horizontalAlignment: Text.AlignHCenter
                    wrapMode: Text.Wrap
                    font: Roost.theme.rowFont
                    color: Roost.theme.textSecondary
                    text: "This kind of file has no view in the window. Open it in the default app."
                }

                Flickable {
                    id: imageView

                    objectName: "artifactsImageView"
                    anchors.fill: parent
                    visible: root.viewerKind === "image"
                    clip: true
                    boundsBehavior: Flickable.StopAtBounds
                    contentWidth: Math.max(width, naturalWidth * scaleNow)
                    contentHeight: Math.max(height, naturalHeight * scaleNow)

                    // The size of the picture as it is, 0 until it is read.
                    property real naturalWidth: 0
                    property real naturalHeight: 0
                    // The newest picture made by the Repeater.
                    property var current: null
                    // Fit only scales a large picture down.
                    readonly property real fitScale: naturalWidth > 0 && naturalHeight > 0 ? Math.min(1, width / naturalWidth, height / naturalHeight) : 1
                    readonly property real scaleNow: root.fitMode ? fitScale : root.zoom

                    ScrollBar.vertical: ScrollBar {}
                    ScrollBar.horizontal: ScrollBar {}

                    // The delegate is made anew when the file or its content
                    // changes: the picture is read again, not taken from the
                    // cache of the path.
                    Repeater {
                        model: root.viewerKind === "image" ? [root.viewKey] : []

                        Image {
                            id: shown

                            objectName: "artifactsImage"
                            onImplicitWidthChanged: imageView.naturalWidth = implicitWidth
                            onImplicitHeightChanged: imageView.naturalHeight = implicitHeight
                            // The delegate that is replaced may go after the
                            // new one is made: only the current one resets
                            // the size.
                            Component.onCompleted: imageView.current = shown
                            Component.onDestruction: {
                                if (imageView.current === shown) {
                                    imageView.current = null;
                                    imageView.naturalWidth = 0;
                                    imageView.naturalHeight = 0;
                                }
                            }

                            source: root.selected === null ? "" : root.fileUrl(root.selected.path)
                            cache: false
                            asynchronous: true
                            smooth: imageView.scaleNow < 1 || imageView.scaleNow !== Math.round(imageView.scaleNow)
                            width: implicitWidth * imageView.scaleNow
                            height: implicitHeight * imageView.scaleNow
                            x: Math.max(0, (imageView.contentWidth - width) / 2)
                            y: Math.max(0, (imageView.contentHeight - height) / 2)
                        }
                    }

                    // The wheel of a mouse and Ctrl with the wheel of a touchpad
                    // zoom; a two-finger scroll of a touchpad pans (the
                    // Flickable), as does dragging the picture.
                    WheelHandler {
                        objectName: "artifactsWheel"
                        acceptedDevices: PointerDevice.Mouse
                        onWheel: event => root.zoomBy(Math.pow(1.0015, event.angleDelta.y))
                    }

                    WheelHandler {
                        objectName: "artifactsPadWheel"
                        acceptedDevices: PointerDevice.TouchPad
                        acceptedModifiers: Qt.ControlModifier
                        onWheel: event => root.zoomBy(Math.pow(1.0015, event.angleDelta.y))
                    }

                    // Pinch of a touchpad or a screen.
                    PinchHandler {
                        id: pinch

                        objectName: "artifactsPinch"
                        target: null
                        property real startScale: 1
                        onActiveChanged: if (active) {
                            startScale = imageView.scaleNow;
                        }
                        onActiveScaleChanged: if (active) {
                            root.setZoom(startScale * activeScale);
                        }
                    }
                }

                Flickable {
                    id: markdownView

                    objectName: "artifactsMarkdownView"
                    anchors.fill: parent
                    visible: root.viewerKind === "markdown"
                    clip: true
                    boundsBehavior: Flickable.StopAtBounds
                    contentWidth: width
                    contentHeight: markdown.implicitHeight + 2 * Roost.theme.panelPadding

                    ScrollBar.vertical: ScrollBar {}

                    Text {
                        id: markdown

                        objectName: "artifactsMarkdown"
                        x: Roost.theme.panelPadding
                        y: Roost.theme.panelPadding
                        width: markdownView.width - 2 * Roost.theme.panelPadding
                        wrapMode: Text.Wrap
                        textFormat: Text.MarkdownText
                        font: Roost.theme.rowFont
                        color: Roost.theme.text
                        linkColor: Roost.theme.accent
                        // Relative pictures and links lie beside the file.
                        baseUrl: root.selected === null ? "" : root.fileUrl(root.directoryOf(root.selected.path)) + "/"
                        text: root.viewerKind === "markdown" ? root.viewText : ""
                        onLinkActivated: link => Qt.openUrlExternally(root.linkUrl(link))
                    }
                }

                Flickable {
                    id: textView

                    objectName: "artifactsTextView"
                    anchors.fill: parent
                    visible: root.viewerKind === "text"
                    clip: true
                    boundsBehavior: Flickable.StopAtBounds
                    contentWidth: Math.max(width, plain.implicitWidth + 2 * Roost.theme.panelPadding)
                    contentHeight: plain.implicitHeight + 2 * Roost.theme.panelPadding

                    ScrollBar.vertical: ScrollBar {}
                    ScrollBar.horizontal: ScrollBar {}

                    TextEdit {
                        id: plain

                        objectName: "artifactsText"
                        x: Roost.theme.panelPadding
                        y: Roost.theme.panelPadding
                        readOnly: true
                        selectByMouse: true
                        wrapMode: TextEdit.NoWrap
                        font: Roost.theme.terminalFont
                        color: Roost.theme.text
                        selectionColor: Roost.theme.selection
                        text: root.viewerKind === "text" ? root.viewText : ""
                    }
                }
            }
        }
    }
}
