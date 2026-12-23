import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Roost.Api
import RoostArtifacts

// The files a session produced (design.md §6, "Панель artifacts.view"): the
// list on the left, newest first, and the viewer of the chosen one on the
// right; in a panel narrower than `stackedBelow` the list is over the viewer.
// The panel shows the session of its input `session`, a SessionRef
// {agent, id}; it opens the list with `<agent>.files.open {session}` while it
// is in the layout and connected, follows `<agent>.files.<id>.changed`, and
// closes the list with `<agent>.files.close` when the session changes or the
// panel goes (the loader sets `unloading`).
//
// The list has two tabs: Results (the files the backend marks `result`: plans,
// files named in a reply or shown by roost-show), newest first, and All files,
// every file grouped by folder with a filter by file name. The chosen tab is
// kept in the
// document `artifacts` of the store (`view.<instanceId>.tab`), the query is
// not.
//
// The viewer is chosen by the extension: an image (png, jpg, jpeg, gif, svg)
// with zoom and pan, Markdown rendered in the theme (ChatMarkdown, the
// renderer of the chat, with the pictures beside the file), txt, log, json and
// csv as read-only monospace text, anything else (html, pdf) only offers the default app. The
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

    // The files of the session, newest first: {group, groupKey, groupTitle,
    // path, name, mtime, size, time, plan, result}; `group` the header of the
    // folder in All files, `groupKey` what
    // tells the folders apart (the folder for the workspace: two folders can
    // have one header), `groupTitle` its whole path for the tooltip; `rawFiles` is the list as the backend sent it ({path, mtime,
    // size, kind?: "plan" or "job", jobPath?, result?: true}), kept to be shown again when
    // the cwd changes.
    property var files: []
    property var rawFiles: []
    // {groupKey: {label, title}} of the folders of `files`.
    property var groupInfo: ({})
    // The backend has answered the open of the session (or sent a change):
    // until then the empty list is not an answer, and no empty text is shown.
    property bool loaded: false
    property string openError: ""
    property string selectedPath: ""
    // applyFiles is replacing the list.
    property bool applying: false

    // The tab shown, "results" or "all", and the query of the filter.
    property string tab: "results"
    property string query: ""
    // The id of the panel in the layout; the tab is kept under it.
    property string instanceId: ""
    // The chosen path of each tab: what the person chose, or what the list
    // settled on while no filter hid it.
    property var picks: ({})

    // The test of a file name by the query, null without a query: without `*`
    // and `?` the name contains the text, with them the whole name is the
    // pattern (`*` any run, `?` one character), case-blind.
    readonly property var matcher: {
        const text = query.trim().toLowerCase();
        if (text === "") {
            return null;
        }
        if (!/[*?]/.test(text)) {
            return name => name.toLowerCase().indexOf(text) >= 0;
        }
        const pattern = new RegExp("^" + text.replace(/[.+^${}()|[\]\\]/g, "\\$&").replace(/\*/g, ".*").replace(/\?/g, ".") + "$");
        return name => pattern.test(name.toLowerCase());
    }

    // The files of All files that the filter lets through: groups by their
    // newest file, files of a group newest first.
    readonly property var shownAll: {
        const list = files.filter(file => matcher === null || matcher(file.name));
        const newest = {};
        for (const file of list) {
            newest[file.groupKey] = Math.max(newest[file.groupKey] ?? 0, file.mtime);
        }
        list.sort((a, b) => a.groupKey === b.groupKey ? b.mtime - a.mtime : newest[b.groupKey] - newest[a.groupKey] || (a.groupKey < b.groupKey ? -1 : 1));
        return list;
    }
    readonly property var shownResults: files.filter(file => file.result).sort((a, b) => b.mtime - a.mtime)
    readonly property var shownFiles: tab === "all" ? shownAll : shownResults
    // Files are there, and none is a result.
    readonly property bool noResults: tab === "results" && shownResults.length === 0

    onShownFilesChanged: reselect()

    // Where the keyboard goes when the item of the panel that has it is
    // hidden: the list, or the button that replaces it.
    readonly property Item keyboardTarget: noResults ? showAllButton : fileList
    // The keyboard is in this panel on a hidden item. Never true of another
    // panel's keyboard.
    readonly property bool strayKeyboard: {
        const held = root.Window.activeFocusItem;
        if (!keyboardTarget.visible || held === null || held.visible) {
            return false;
        }
        for (let item = held; item !== null; item = item.parent) {
            if (item === root) {
                return true;
            }
        }
        return false;
    }
    // Later: the views of a change of the tab are not all shown or hidden yet.
    onStrayKeyboardChanged: Qt.callLater(rescueKeyboard)

    function rescueKeyboard() {
        if (strayKeyboard) {
            keyboardTarget.forceActiveFocus(Qt.OtherFocusReason);
        }
    }

    // The chosen file of the shown tab: the pick, if the list shows it, else
    // the file that is chosen now, else the first. A filter that hides the
    // pick does not forget it.
    function reselect() {
        const reading = markdown.activeFocus || plain.activeFocus;
        const pick = picks[tab];
        let path = shownFiles.some(file => file.path === pick) ? pick : "";
        if (path === "" && shownFiles.some(file => file.path === selectedPath)) {
            path = selectedPath;
        }
        if (path === "" && shownFiles.length > 0) {
            path = shownFiles[0].path;
        }
        // The list moves its own current row when the model is replaced; the
        // choice is the path, and the row follows it.
        applying = true;
        selectedPath = path;
        // Before the model, not by a binding: a list given its new model while
        // it still has sections keeps a header of the old tab.
        fileList.section.property = tab === "all" ? "groupKey" : "";
        fileList.model = shownFiles;
        fileList.currentIndex = shownFiles.findIndex(file => file.path === path);
        applying = false;
        // The new model starts at its top: the choice is brought into view.
        fileList.choiceSeen = true;
        Qt.callLater(fileList.keepChoice);
        if ((tab === "results" || matcher === null) && path !== "") {
            remember(path);
        }
        // The document that had the keyboard is gone with its file.
        // A hidden item keeps the focus it has: the kind tells what is seen.
        if (reading && !(markdown.activeFocus && viewerKind === "markdown") && !(plain.activeFocus && viewerKind === "text")) {
            if (files.length > 0) {
                fileList.forceActiveFocus();
            } else {
                // The list goes with the last file: the panel itself.
                markdown.focus = false;
                plain.focus = false;
                root.forceActiveFocus();
            }
        }
    }

    function remember(path) {
        if (picks[tab] !== path) {
            const next = Object.assign({}, picks);
            next[tab] = path;
            picks = next;
        }
    }

    function choose(index) {
        if (index >= 0 && index < shownFiles.length) {
            selectedPath = shownFiles[index].path;
            remember(selectedPath);
        }
    }

    readonly property var selected: {
        for (const file of shownFiles) {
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
    // The Markdown to render and the folder its pictures lie in, "" for another
    // kind: apart from `viewText`, so that a change of the chosen file never
    // renders the text of the one before.
    property string viewMarkdown: ""
    property string viewFolder: ""
    // The file the viewer has been showing.
    property string viewPath: ""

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

    // A narrow panel puts the list over the viewer. Only the width decides, and
    // nothing of the layout changes the width or `minimumWidth`.
    readonly property int stackedBelow: Math.round(720 * Roost.theme.fontScale)
    readonly property bool narrow: width < stackedBelow

    // Stacked, the filter is in the line of the tabs when 16 letters fit there.
    // The width of the tabs is taken without the query, which changes the
    // count while the person types.
    readonly property bool filterInline: {
        const typed = (String(files.length).length - String(shownAll.length).length) * Math.ceil(metrics.averageCharacterWidth);
        const room = width - 2 * Roost.theme.panelPadding - plate.implicitWidth - typed - Roost.theme.space;
        return narrow && room >= Math.ceil(16 * metrics.averageCharacterWidth);
    }
    // The filter under the line of the tabs, when it is there.
    readonly property real filterRow: Roost.theme.space + filterField.implicitHeight

    // The list over the viewer is as high as its rows, up to 36% of the panel,
    // less where the file would get under four lines, and never lower than the
    // filter and one row (with its group header).
    readonly property real listTop: (filterField.visible && !filterInline ? filterRow : 0) + Roost.theme.spaceSmall
    readonly property real rowLeast: Math.max(Roost.theme.controlHeight, Math.ceil(metrics.lineSpacing) + 12)
    readonly property real groupHeight: Math.max(24, Math.ceil(labelMetrics.lineSpacing) + Roost.theme.space + Roost.theme.spaceSmall)
    // Under the list: the name of the file and four lines of it.
    readonly property real fileLeast: viewerHead.implicitHeight + 2 * Roost.theme.spaceSmall + 2 + Roost.theme.panelPadding + Math.ceil(4 * Math.max(metrics.lineSpacing, terminalMetrics.lineSpacing))
    // A row of Results may have two lines and has no header over it.
    readonly property real stackedListLeast: listTop + (tab === "all" ? groupHeight + rowLeast : Math.max(rowLeast, Math.ceil(metrics.lineSpacing + labelMetrics.lineSpacing) + 12))
    readonly property real stackedListHeight: {
        const rows = tabEmptyLabel.visible ? tabEmptyLabel.implicitHeight + 2 * Roost.theme.panelPadding : Math.ceil(fileList.contentHeight);
        const most = Math.min(Math.round(height * 0.36), height - content.headHeight - fileLeast);
        return Math.max(stackedListLeast, Math.min(listTop + rows, most));
    }

    readonly property real minimumWidth: Math.max(listLeast, Roost.theme.panelPadding + Roost.theme.space + 80 + 2 * (Roost.theme.iconButtonSize + Roost.theme.spaceSmall) + fitButton.implicitWidth + sizeButton.implicitWidth + 2 * Roost.theme.spaceSmall)
    // Stacked, the tabs, the list, the name of the file and four lines of it
    // lie one over another. The list is that of All files on both tabs: a
    // click on a tab does not move the window.
    readonly property real minimumHeight: {
        const usual = 2 * Roost.theme.panelPadding + Math.ceil(10 * metrics.lineSpacing);
        const list = (filterInline ? 0 : filterRow) + Roost.theme.spaceSmall + groupHeight + rowLeast;
        return narrow ? Math.max(usual, Math.ceil(content.headHeight + list + fileLeast)) : usual;
    }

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

    // The mark of a row. Tabler Icons, icons/outline/list-check.svg,
    // photo.svg, file-text.svg and file.svg (THIRD_PARTY_LICENSES).
    function iconOf(file) {
        if (file.plan) {
            return '<path d="M3.5 5.5l1.5 1.5l2.5 -2.5"/><path d="M3.5 11.5l1.5 1.5l2.5 -2.5"/><path d="M3.5 17.5l1.5 1.5l2.5 -2.5"/><path d="M11 6l9 0"/><path d="M11 12l9 0"/><path d="M11 18l9 0"/>';
        }
        const kind = kindOf(file.path);
        if (kind === "image") {
            return '<path d="M15 8h.01"/><path d="M3 6a3 3 0 0 1 3 -3h12a3 3 0 0 1 3 3v12a3 3 0 0 1 -3 3h-12a3 3 0 0 1 -3 -3v-12z"/><path d="M3 16l5 -5c.928 -.893 2.072 -.893 3 0l5 5"/><path d="M14 14l1 -1c.928 -.893 2.072 -.893 3 0l3 3"/>';
        }
        const sheet = '<path d="M14 3v4a1 1 0 0 0 1 1h4"/><path d="M17 21h-10a2 2 0 0 1 -2 -2v-14a2 2 0 0 1 2 -2h7l5 5v11a2 2 0 0 1 -2 2z"/>';
        return kind === "external" ? sheet : sheet + '<path d="M9 9l1 0"/><path d="M9 13l6 0"/><path d="M9 17l6 0"/>';
    }

    // The HTML of the Markdown file: raw HTML is off, a remote picture is cut,
    // so a document asks nothing of the network.
    function markdownHtml(revision) {
        const colors = {
            "comment": Roost.theme.textSecondary,
            "keyword": Roost.theme.accent,
            "string": Roost.theme.stateWorking,
            "number": Roost.theme.warning,
            "deleted": Roost.theme.error,
            "inserted": Roost.theme.stateWorking,
            "link": Roost.theme.accent,
            "heading": Roost.theme.textStrong,
            "muted": Roost.theme.textMuted
        };
        return ChatMarkdown.html(viewMarkdown, Roost.theme.rowFont, Roost.theme.terminalFont, colors, codePadding, codeLabelHeight, {
            "baseDir": viewFolder,
            "headingFont": Roost.theme.groupFont,
            "subheadingFont": Roost.theme.withWeight(Roost.theme.rowFont, Font.DemiBold),
            "tableMargin": Roost.theme.space
        });
    }

    function fileUrl(path) {
        return "file://" + path.split("/").map(part => encodeURIComponent(part)).join("/");
    }

    function directoryOf(path) {
        return path.slice(0, Math.max(0, path.lastIndexOf("/")));
    }

    // What a click on a link of a markdown file opens, "" for nothing. The
    // document is written by an agent from data of others, so the scheme is
    // not its to choose (as in the chat), and a relative link opens only a file
    // of a kind that the panel shows itself: never a program or a script.
    function linkUrl(link) {
        if (/^(https?|mailto):/i.test(link)) {
            return link;
        }
        const file = selected === null ? "" : ArtifactFiles.linkedFile(directoryOf(selected.path), link);
        return file !== "" && kindOf(file) !== "external" ? fileUrl(file) : "";
    }

    function openLink(link) {
        const url = linkUrl(link);
        if (url === "") {
            console.info("artifacts: a link is not opened: " + link);
        } else {
            Qt.openUrlExternally(url);
        }
    }

    // The header and the key of the folder of a file: `plans` for the plans,
    // `job` (`job/<sub>`) for the job folder, which lies in
    // ~/.claude/jobs/<id>, a long path that tells nothing (`jobPath` is the
    // path inside it). For the rest the folder relative to the cwd, the cwd
    // itself under its own name, and "in <folder>" outside it (`outside`), the
    // home as "~". The backend sends canonical paths, so the cwd is
    // taken canonical too.
    function placeOf(path, kind, jobPath) {
        if (kind === "plan") {
            return {
                "group": "plans",
                "key": "plans"
            };
        }
        if (jobPath) {
            const sub = directoryOf(jobPath);
            const group = sub === "" ? "job" : "job/" + sub;
            return {
                "group": group,
                "key": group
            };
        }
        const directory = directoryOf(path);
        if (cwd !== "" && directory === cwd) {
            return {
                "group": cwd.slice(cwd.lastIndexOf("/") + 1) || "/",
                "key": directory
            };
        }
        if (cwd !== "" && directory.startsWith(cwd + "/")) {
            return {
                "group": directory.slice(cwd.length + 1),
                "key": directory
            };
        }
        const home = ArtifactFiles.homePath();
        const shown = home !== "" && home !== "/" && (directory === home || directory.startsWith(home + "/")) ? "~" + directory.slice(home.length) : directory;
        // Without a cwd nothing is known to be outside it.
        return {
            "group": cwd !== "" ? "in " + shown : shown,
            "key": directory,
            "outside": cwd !== ""
        };
    }

    function shownTime(mtime) {
        const when = new Date(mtime);
        const today = new Date();
        const sameDay = when.getFullYear() === today.getFullYear() && when.getMonth() === today.getMonth() && when.getDate() === today.getDate();
        return Qt.formatDateTime(when, sameDay ? "HH:mm" : "d MMM HH:mm");
    }

    // `list` is the `files` of the answer or of the event: [{path, mtime,
    // size, kind?, jobPath?, result?}] (`kind` is "plan" or "job"; `jobPath`
    // only with "job"; a file without `result` is no result).
    function applyFiles(list) {
        rawFiles = list ?? [];
        const entries = [];
        for (const file of (list ?? [])) {
            const path = String(file.path);
            const place = placeOf(path, file.kind, file.jobPath ? String(file.jobPath) : "");
            entries.push({
                "group": place.group,
                "groupKey": place.key,
                "groupTitle": directoryOf(path),
                "path": path,
                "name": path.slice(path.lastIndexOf("/") + 1),
                "mtime": Number(file.mtime),
                "size": Number(file.size ?? 0),
                "time": shownTime(Number(file.mtime)),
                "plan": file.kind === "plan",
                "outside": place.outside === true,
                "result": file.result === true
            });
        }
        const titles = {};
        for (const entry of entries) {
            titles[entry.groupKey] = {
                "label": entry.group,
                "title": entry.groupTitle
            };
        }
        groupInfo = titles;
        // The new `files` makes `shownFiles`, which reselects.
        files = entries;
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
        groupInfo = {};
        loaded = false;
        openError = "";
        selectedPath = "";
        picks = {};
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
        // A file that is written again stays where it is read: the text is
        // replaced, not emptied first.
        const path = selected === null ? "" : selected.path;
        if (path !== viewPath) {
            viewPath = path;
            viewText = "";
            viewMarkdown = "";
            markdownView.contentX = 0;
            markdownView.contentY = 0;
        }
        viewNote = "";
        if (selected === null || (viewerKind !== "text" && viewerKind !== "markdown")) {
            return;
        }
        const read = ArtifactFiles.readText(selected.path, maxTextBytes);
        if (read.error !== "") {
            viewText = "";
            viewMarkdown = "";
            viewNote = "The file could not be read: " + read.error;
            return;
        }
        viewText = read.text;
        if (viewerKind === "markdown") {
            viewFolder = directoryOf(selected.path);
            viewMarkdown = read.text;
        }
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
            Roost.commands.registerCommand("artifacts.filter", () => {
                root.focusFilter();
                return null;
            });
        }
        readTab();
        refreshCwd();
        sync();
    }

    FontMetrics {
        id: metrics

        font: Roost.theme.rowFont
    }

    FontMetrics {
        id: labelMetrics

        font: Roost.theme.metaFont
    }

    FontMetrics {
        id: terminalMetrics

        font: Roost.theme.terminalFont
    }

    // The indent of a level of a list in a document: 20 at the usual font.
    readonly property int listIndent: 4 * Math.round(metrics.height * 1.25 / 4)

    // The room of the card of a block of code, as in the chat.
    readonly property int codePadding: 12 * Math.max(1, Math.round(metrics.height / 16))
    readonly property real codeLabelHeight: 4 * Math.ceil(Math.max(labelMetrics.height, 24) / 4)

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
                text: "Files that the session writes in its working directory, its plans and the files in its own folder appear here."
            }
        }
    }

    // The list grows with the font: not narrower than 20 letters of rowFont
    // or the tabs.
    readonly property real listLeast: Math.max(200, Math.ceil(20 * metrics.averageCharacterWidth), plate.implicitWidth + 2 * Roost.theme.panelPadding)
    readonly property real listWidth: Math.max(Math.round(280 * Roost.theme.fontScale), listLeast)
    readonly property var tabsModel: [
        {
            "name": "results",
            "label": "Results",
            "count": root.shownResults.length
        },
        {
            "name": "all",
            "label": "All files",
            "count": root.shownAll.length
        }
    ]

    // Counts the writes of the tab to the store.
    property int tabSaves: 0
    // Set when the person has chosen a tab: the saved one no longer replaces it.
    property bool tabTouched: false

    // A tab chosen by a click or an arrow; with `keyboard` the strip keeps (or
    // takes) the keyboard. The choice is kept in the document of the plugin.
    function showTab(name, keyboard) {
        // The keyboard moves first: a tab that has it cannot stop being the
        // stop of Tab.
        const target = tabRepeater.itemAt(name === "all" ? 1 : 0);
        if (target !== null && (keyboard || tabRepeater.itemAt(0).activeFocus || tabRepeater.itemAt(1).activeFocus)) {
            target.forceActiveFocus(Qt.TabFocusReason);
        }
        tabTouched = true;
        if (tab === name) {
            return;
        }
        tab = name;
        if (instanceId !== "" && Roost.store !== null) {
            tabSaves++;
            Roost.store.patch("artifacts", {
                "view": {
                    [instanceId]: {
                        "tab": name
                    }
                }
            }, error => {
                if (error) {
                    console.warn("artifacts: the tab was not saved:", root.errorText(error));
                }
            });
        }
    }

    // The tab kept for this panel, unless one was chosen since.
    function readTab() {
        if (instanceId === "" || Roost.store === null || !Roost.connected) {
            return;
        }
        Roost.store.get("artifacts", (error, result) => {
            const saved = error ? "" : result?.document?.view?.[root.instanceId]?.tab;
            if (root.tabTouched) {
                return;
            }
            if (saved === "results" || saved === "all") {
                root.tab = saved;
            } else if (saved === "workspace" || saved === "agent") {
                // The tabs of earlier versions, both in All files now.
                root.tab = "all";
            }
        });
    }

    function focusList() {
        fileList.forceActiveFocus(Qt.TabFocusReason);
    }

    // artifacts.filter: the keyboard in the filter, its text selected.
    function focusFilter() {
        if (files.length > 0) {
            showTab("all", false);
            filterField.forceActiveFocus(Qt.ShortcutFocusReason);
            filterField.selectAll();
        }
    }

    // What was last announced for the filter: the counts of the tabs for the
    // query now, said after the lists are filtered anew.
    property string announcement: ""

    function announceCounts() {
        announcement = shownAll.length + " in All files";
        Accessible.announce(announcement, Accessible.Polite);
    }

    onQueryChanged: Qt.callLater(announceCounts)

    Connections {
        target: Roost

        function onConnectedChanged() {
            root.readTab();
        }
    }

    Item {
        id: content

        objectName: "artifactsContent"
        anchors.fill: parent
        visible: root.files.length > 0

        // Side by side, one line across the panel: the tabs over the list, the
        // name and the buttons over the viewer. Stacked: the tabs, the list,
        // the name and the viewer. The items are the same in both, so the
        // choice, the scroll and the keyboard stay; declared in the order of
        // Tab, the list before the file.
        readonly property real headHeight: root.narrow ? Math.max(tabsCell.implicitHeight, root.filterInline ? filterField.implicitHeight + 2 * Roost.theme.spaceSmall : 0) : Math.max(tabsCell.implicitHeight, viewerHead.implicitHeight + 2 * Roost.theme.spaceSmall)
        readonly property real bodyTop: headHeight + 1

        Item {
            id: tabsCell

            width: root.narrow ? content.width : root.listWidth
            height: content.headHeight
            implicitHeight: plate.implicitHeight + 2 * Roost.theme.spaceSmall

            // The tabs: a plate with two segments, the chosen one a
            // card (as the questions of a chat dialog). One stop of Tab,
            // the chosen tab; the arrows switch.
            Rectangle {
                id: plate

                objectName: "artifactsTabs"
                x: Roost.theme.panelPadding
                anchors.verticalCenter: parent.verticalCenter
                width: implicitWidth
                height: implicitHeight
                implicitWidth: plateRow.implicitWidth + 2 * Roost.theme.space
                implicitHeight: plateRow.implicitHeight + 2 * Roost.theme.space
                radius: Roost.theme.radiusControl
                color: Roost.theme.canvas
                Accessible.role: Accessible.PageTabList
                Accessible.name: "Files"

                Row {
                    id: plateRow

                    // The ring of a segment (2 + cursorRingWidth) stays inside
                    // the plate and off the other segment.
                    x: Roost.theme.space
                    y: Roost.theme.space
                    spacing: Roost.theme.space

                    Repeater {
                        id: tabRepeater

                        // Not the array itself: a new count would make
                        // the tabs anew, under the keyboard and the mouse.
                        model: 2

                        RoostTab {
                            id: tabButton

                            required property int index
                            readonly property var info: root.tabsModel[index]
                            // Results shows no trace of the query.
                            readonly property int shownCount: info.name === "all" && root.tab !== "all" ? root.files.length : info.count

                            objectName: "artifactsTab"
                            current: root.tab === info.name
                            focusPolicy: current ? Qt.TabFocus : Qt.NoFocus
                            width: implicitWidth
                            label: info.label
                            count: shownCount
                            onClicked: root.showTab(info.name, false)
                            Keys.onLeftPressed: root.showTab("results", true)
                            Keys.onRightPressed: root.showTab("all", true)
                            Keys.onPressed: event => {
                                if (event.key === Qt.Key_Home || event.key === Qt.Key_End) {
                                    root.showTab(event.key === Qt.Key_Home ? "results" : "all", true);
                                    event.accepted = true;
                                }
                            }
                            Accessible.role: Accessible.PageTab
                            Accessible.name: info.label + ", " + shownCount + (shownCount === 1 ? " file" : " files")
                            Accessible.selected: current
                        }
                    }
                }
            }
        }

        Rectangle {
            y: content.headHeight
            width: content.width
            height: 1
            color: Roost.theme.line
        }

        // Results is empty: the way to the rest.
        Item {
            objectName: "artifactsNoResults"
            y: content.bodyTop
            width: content.width
            height: content.height - y
            visible: root.noResults

            Column {
                anchors.centerIn: parent
                width: Math.min(parent.width - 2 * Roost.theme.panelPadding, 360)
                spacing: Roost.theme.spaceSmall

                Label {
                    objectName: "artifactsNoResultsTitle"
                    width: parent.width
                    horizontalAlignment: Text.AlignHCenter
                    wrapMode: Text.Wrap
                    font: Roost.theme.headingFont
                    color: Roost.theme.textStrong
                    text: "No results yet."
                }

                Label {
                    width: parent.width
                    horizontalAlignment: Text.AlignHCenter
                    wrapMode: Text.Wrap
                    font: Roost.theme.metaFont
                    color: Roost.theme.textSecondary
                    text: "Plans and the files the agent names in its replies appear here."
                    bottomPadding: Roost.theme.spaceSmall
                }

                RoostButton {
                    id: showAllButton

                    objectName: "artifactsShowAll"
                    // As `noResults` is at the start.
                    focus: true
                    anchors.horizontalCenter: parent.horizontalCenter
                    text: "Show all " + root.files.length + (root.files.length === 1 ? " file" : " files")
                    // The button says how many there are: no filter.
                    onClicked: {
                        root.query = "";
                        root.showTab("all", false);
                        root.focusList();
                    }
                }
            }
        }

        RoostField {
            id: filterField

            objectName: "artifactsFilter"
            // In the line of the tabs, or over the list.
            x: root.filterInline ? plate.x + plate.width + Roost.theme.space : Roost.theme.panelPadding
            y: root.filterInline ? (content.headHeight - height) / 2 : content.bodyTop + Roost.theme.space
            width: (root.narrow ? content.width : root.listWidth) - x - Roost.theme.panelPadding
            height: implicitHeight
            visible: root.tab === "all"
            minHeight: Roost.theme.controlHeight
            placeholderText: "Filter by name, e.g. *.md"
            Accessible.name: "Filter files by name"
            text: root.query
            onTextEdited: root.query = text
            Keys.onDownPressed: root.focusList()
            Keys.onReturnPressed: root.focusList()
            Keys.onEnterPressed: root.focusList()
            Keys.onEscapePressed: {
                if (text !== "") {
                    root.query = "";
                } else {
                    root.focusList();
                }
            }
        }

        Item {
            id: listColumn

            y: content.bodyTop
            width: root.narrow ? content.width : root.listWidth
            height: root.narrow ? root.stackedListHeight : content.height - y
            visible: !root.noResults
            Item {
                anchors.fill: parent
                anchors.topMargin: root.listTop

                Label {
                    id: tabEmptyLabel

                    objectName: "artifactsTabEmpty"
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.top: parent.top
                    anchors.margins: Roost.theme.panelPadding
                    anchors.leftMargin: 20 // grid-exception: 18-style.md, left of the panel title
                    visible: root.tab === "all" && root.shownAll.length === 0
                    wrapMode: Text.Wrap
                    font: Roost.theme.metaFont
                    color: Roost.theme.textMuted
                    text: "No file names match \"" + root.query.trim() + "\". Esc clears the filter."
                }

                ListView {
                    id: fileList

                    objectName: "artifactsList"
                    anchors.fill: parent
                    clip: true
                    // Set by `reselect`, with the cursor.
                    model: []
                    currentIndex: -1
                    keyNavigationEnabled: true
                    activeFocusOnTab: true
                    boundsBehavior: Flickable.StopAtBounds
                    Accessible.role: Accessible.List
                    Accessible.name: root.tab === "all" ? "All files" : "Results"
                    Keys.onEscapePressed: event => {
                        event.accepted = root.tab === "all" && root.query !== "";
                        if (event.accepted) {
                            root.query = "";
                        }
                    }

                    onCurrentIndexChanged: {
                        if (!root.applying) {
                            root.choose(currentIndex);
                        }
                    }

                    ScrollBar.vertical: ScrollBar {}

                    // Stacked, the list is short: a new height keeps in view
                    // the chosen row that was in view, and leaves the scroll of
                    // a person who has gone elsewhere.
                    property real lastHeight: 0
                    property bool choiceSeen: false
                    function keepChoice() {
                        if (choiceSeen && root.narrow && currentIndex >= 0) {
                            positionViewAtIndex(currentIndex, ListView.Contain);
                        }
                        choiceSeen = false;
                    }
                    onHeightChanged: {
                        const row = currentItem;
                        choiceSeen = choiceSeen || (row !== null && row.y >= contentY && row.y + row.height <= contentY + lastHeight);
                        lastHeight = height;
                        Qt.callLater(keepChoice);
                    }

                    // The headers are no stops of the cursor.
                    section.criteria: ViewSection.FullString
                    section.delegate: Item {
                        id: groupHead

                        required property string section

                        width: ListView.view.width
                        height: Math.max(24, Math.ceil(groupLabel.implicitHeight) + Roost.theme.space + Roost.theme.spaceSmall)
                        Accessible.role: Accessible.Heading
                        readonly property var info: root.groupInfo[section] ?? {
                            "label": section,
                            "title": section
                        }

                        Accessible.name: info.label

                        Label {
                            id: groupLabel

                            objectName: "artifactsGroup"
                            anchors.left: parent.left
                            anchors.right: parent.right
                            anchors.bottom: parent.bottom
                            anchors.leftMargin: 20 // grid-exception: 18-style.md, left of the panel title
                            anchors.rightMargin: Roost.theme.panelPadding
                            anchors.bottomMargin: Roost.theme.spaceSmall
                            elide: Text.ElideMiddle
                            font: Roost.theme.withWeight(Roost.theme.metaFont, Font.DemiBold)
                            color: Roost.theme.textSecondary
                            text: groupHead.info.label

                            ToolTip.visible: groupTip.hovered
                            ToolTip.delay: 600
                            ToolTip.text: groupHead.info.title

                            HoverHandler {
                                id: groupTip
                            }
                        }
                    }

                    delegate: Rectangle {
                        id: row

                        required property var modelData
                        required property int index
                        readonly property bool current: ListView.isCurrentItem
                        // In Results a plan is "Plan", its file name the
                        // second line.
                        readonly property bool planResult: modelData.plan && root.tab === "results"
                        readonly property string title: planResult ? "Plan" : modelData.name
                        // All files says the place in the header.
                        readonly property string detail: planResult ? modelData.name : root.tab === "results" && modelData.outside ? modelData.group : ""

                        objectName: "artifactsRow"
                        width: ListView.view.width
                        height: Math.max(Roost.theme.controlHeight, Math.ceil(lines.implicitHeight) + 12)
                        color: current ? Roost.theme.selectedBackground : rowMouse.containsMouse ? Roost.theme.hoverBackground : "transparent"
                        Accessible.role: Accessible.ListItem
                        Accessible.name: (planResult ? "Plan, " : "") + modelData.name + ", " + modelData.group + ", " + modelData.time
                        Accessible.selected: current

                        // The chosen file, as the open session.
                        Rectangle {
                            visible: row.current
                            x: 3
                            anchors.verticalCenter: parent.verticalCenter
                            width: 3
                            height: parent.height - 2 * Roost.theme.space
                            radius: 2
                            color: Roost.theme.accent
                        }

                        // The cursor, while the keyboard is in the list.
                        Rectangle {
                            objectName: "artifactsCursor"
                            anchors.fill: parent
                            visible: row.current && fileList.activeFocus
                            color: "transparent"
                            border.width: Roost.theme.cursorRingWidth
                            border.color: Roost.theme.focus
                        }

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
                            anchors.leftMargin: 20 // grid-exception: 18-style.md, left of the panel title
                            anchors.rightMargin: Roost.theme.panelPadding
                            spacing: Roost.theme.space

                            Icon {
                                objectName: "artifactsIcon"
                                size: Math.round(16 * Roost.theme.fontScale)
                                paths: root.iconOf(row.modelData)
                                color: row.current ? Roost.theme.accent : Roost.theme.textSecondary
                            }

                            ColumnLayout {
                                id: lines

                                Layout.fillWidth: true
                                spacing: 0

                                Label {
                                    objectName: "artifactsName"
                                    Layout.fillWidth: true
                                    elide: Text.ElideMiddle
                                    font: row.current ? Roost.theme.withWeight(Roost.theme.rowFont, Font.DemiBold) : Roost.theme.rowFont
                                    color: row.current ? Roost.theme.accent : Roost.theme.textStrong
                                    text: row.title
                                }

                                Label {
                                    objectName: "artifactsDetail"
                                    Layout.fillWidth: true
                                    visible: row.detail !== ""
                                    elide: Text.ElideMiddle
                                    font: Roost.theme.metaFont
                                    color: Roost.theme.textSecondary
                                    text: row.detail
                                }
                            }

                            Label {
                                objectName: "artifactsTime"
                                font: Roost.theme.withWeight(Roost.theme.metaFont, Roost.theme.metaFont.weight, true)
                                color: Roost.theme.textSecondary
                                text: row.modelData.time
                            }
                        }
                    }
                }
            }
        }

        // Between the list and the viewer: upright, or across under the list.
        // Side by side it starts at the top, through the line of the tabs.
        Rectangle {
            objectName: "artifactsSplit"
            x: root.narrow ? 0 : root.listWidth
            y: root.narrow ? listColumn.y + listColumn.height : 0
            width: root.narrow ? content.width : 1
            height: root.narrow ? 1 : content.height
            visible: !root.noResults
            color: Roost.theme.line
        }

        RowLayout {
            id: viewerHead

            objectName: "artifactsViewerHead"
            x: (root.narrow ? 0 : root.listWidth + 1) + Roost.theme.panelPadding
            y: root.narrow ? listColumn.y + listColumn.height + 1 + Roost.theme.spaceSmall : (content.headHeight - height) / 2
            width: content.width - x - Roost.theme.space
            height: implicitHeight
            spacing: Roost.theme.spaceSmall
            visible: root.selected !== null

            // The two buttons with words are pictures when the title would
            // be left with less than 80 (the least of a panel title,
            // 18-style.md): the width of the words is the width of the
            // buttons that are always there, so no loop.
            readonly property real wordsWidth: (fitButton.visible ? fitButton.implicitWidth + spacing : 0) + (sizeButton.visible ? sizeButton.implicitWidth + spacing : 0) + openButton.implicitWidth + spacing + revealButton.implicitWidth + spacing
            readonly property bool compact: width - Roost.theme.panelPadding - Roost.theme.space < 80 + wordsWidth

            Label {
                objectName: "artifactsViewerTitle"
                Layout.fillWidth: true
                elide: Text.ElideMiddle
                font: Roost.theme.headingFont
                color: Roost.theme.textStrong
                text: root.selected === null ? "" : root.selected.name
            }

            RoostButton {
                id: fitButton

                objectName: "artifactsFit"
                visible: root.viewerKind === "image"
                variant: "quiet"
                text: "Fit"
                onClicked: root.fitMode = true
            }

            RoostButton {
                id: sizeButton

                objectName: "artifactsActualSize"
                visible: root.viewerKind === "image"
                variant: "quiet"
                text: "100%"
                onClicked: root.setZoom(1)
            }

            RoostButton {
                id: openButton

                objectName: "artifactsOpen"
                visible: !viewerHead.compact
                variant: root.viewerKind === "external" ? "primary" : "normal"
                text: "Open"
                onClicked: root.openExternal()
            }

            RoostButton {
                id: revealButton

                objectName: "artifactsReveal"
                visible: !viewerHead.compact
                text: "Show in folder"
                onClicked: root.reveal()
            }

            RoostIconButton {
                objectName: "artifactsOpenIcon"
                visible: viewerHead.compact
                variant: root.viewerKind === "external" ? "primary" : "quiet"
                tip: "Open"
                // Tabler Icons, icons/outline/external-link.svg (THIRD_PARTY_LICENSES).
                paths: '<path d="M12 6h-6a2 2 0 0 0 -2 2v10a2 2 0 0 0 2 2h10a2 2 0 0 0 2 -2v-6"/><path d="M11 13l9 -9"/><path d="M15 4h5v5"/>'
                onClicked: root.openExternal()
            }

            RoostIconButton {
                objectName: "artifactsRevealIcon"
                visible: viewerHead.compact
                tip: "Show in folder"
                // Tabler Icons, icons/outline/folder.svg (THIRD_PARTY_LICENSES).
                paths: '<path d="M5 4h4l3 3h7a2 2 0 0 1 2 2v8a2 2 0 0 1 -2 2h-14a2 2 0 0 1 -2 -2v-11a2 2 0 0 1 2 -2"/>'
                onClicked: root.reveal()
            }
        }

        ColumnLayout {
            id: viewer

            objectName: "artifactsViewer"
            x: root.narrow ? 0 : root.listWidth + 1
            y: !root.narrow ? content.bodyTop : viewerHead.visible ? viewerHead.y + viewerHead.height + Roost.theme.spaceSmall : listColumn.y + listColumn.height + 1
            width: content.width - x
            height: content.height - y
            visible: !root.noResults
            spacing: 0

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

                Label {
                    objectName: "artifactsNoChoice"
                    anchors.centerIn: parent
                    width: parent.width - 2 * Roost.theme.panelPadding
                    horizontalAlignment: Text.AlignHCenter
                    wrapMode: Text.Wrap
                    visible: root.selected === null
                    font: Roost.theme.metaFont
                    color: Roost.theme.textMuted
                    text: "No file chosen"
                }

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
                    // Sideways only for what is wider than the column (a
                    // table, a picture in one).
                    readonly property bool sideways: markdown.over > 0
                    contentWidth: sideways ? markdown.x + markdown.width + Roost.theme.panelPadding : width
                    contentHeight: markdown.implicitHeight + 2 * Roost.theme.panelPadding
                    onSidewaysChanged: if (!sideways) {
                        contentX = 0;
                    }

                    ScrollBar.vertical: ScrollBar {}
                    ScrollBar.horizontal: ScrollBar {
                        objectName: "artifactsMarkdownSidewaysBar"
                        parent: markdownView.parent
                        anchors.left: markdownView.left
                        anchors.right: markdownView.right
                        anchors.bottom: markdownView.bottom
                        // Clear of the ring of the panel along its edge.
                        anchors.bottomMargin: Roost.theme.cursorRingWidth + Roost.theme.spaceSmall
                        visible: markdownView.visible && markdownView.sideways
                        policy: ScrollBar.AlwaysOn
                    }

                    TextEdit {
                        id: markdown

                        objectName: "artifactsMarkdown"
                        // The line is not longer than `readableColumns`
                        // letters, in the middle of a wider viewer.
                        readonly property real most: Math.ceil(Roost.theme.readableColumns * metrics.averageCharacterWidth)
                        readonly property real column: Math.min(most, markdownView.width - 2 * Roost.theme.panelPadding)
                        // What is wider than the column lies in the item
                        // too, or it takes no click: the padding keeps the
                        // text wrapped at the column.
                        // Not a binding: `over` changes what it is read
                        // from.
                        property real over: 0
                        function fit() {
                            const next = contentWidth > column + 1 ? contentWidth - column : 0;
                            if (Math.abs(next - over) > 0.5) {
                                over = next;
                            }
                        }
                        onContentWidthChanged: Qt.callLater(fit)
                        onColumnChanged: Qt.callLater(fit)
                        x: Math.max(Roost.theme.panelPadding, Math.round((markdownView.width - column) / 2))
                        y: Roost.theme.panelPadding
                        width: column + over
                        rightPadding: over
                        textFormat: TextEdit.RichText
                        wrapMode: TextEdit.Wrap
                        font: Roost.theme.rowFont
                        color: Roost.theme.text
                        readOnly: true
                        selectByMouse: true
                        selectByKeyboard: true
                        // As in the chat: a plain click leaves the keys of
                        // the panel where they are, a selection takes the
                        // keyboard, so that Copy reaches it.
                        activeFocusOnPress: false
                        persistentSelection: true
                        cursorVisible: false
                        selectionColor: Roost.theme.selection
                        selectedTextColor: Roost.theme.textStrong
                        // `revision` grows when code has been coloured: it
                        // is read so that the binding runs again.
                        readonly property string html: root.viewMarkdown === "" ? "" : root.markdownHtml(ChatMarkdown.revision)
                        // As in the chat: a selection that the new HTML
                        // still has at the same place is put back, without
                        // taking the keyboard. So is the place of reading.
                        property bool restoring: false
                        function setHtml() {
                            const from = selectionStart;
                            const to = selectionEnd;
                            const selected = selectedText;
                            const x = markdownView.contentX;
                            const y = markdownView.contentY;
                            ChatMarkdown.setIndentWidth(textDocument, root.listIndent);
                            text = html;
                            if (selected !== "" && getText(from, to) === selected) {
                                restoring = true;
                                select(from, to);
                                restoring = false;
                            }
                            markdownView.contentX = Math.max(0, Math.min(x, markdownView.contentWidth - markdownView.width));
                            markdownView.contentY = Math.max(0, Math.min(y, markdownView.contentHeight - markdownView.height));
                        }
                        onHtmlChanged: setHtml()
                        // The metrics of a new font come after the HTML.
                        readonly property int listIndent: root.listIndent
                        onListIndentChanged: ChatMarkdown.setIndentWidth(textDocument, listIndent)
                        Component.onCompleted: setHtml()
                        onSelectedTextChanged: if (selectedText !== "" && !restoring) {
                            forceActiveFocus();
                        }
                        onLinkActivated: link => root.openLink(link)

                        // The cards of the blocks of code: the plate behind
                        // the text and the language, no Copy.
                        readonly property var codeBlocks: ChatMarkdown.codeBlocks(markdown.textDocument, markdown.text, markdown.width, markdown.contentWidth, markdown.contentHeight, root.codePadding, root.codeLabelHeight)
                        // A layout drops the margin of the first block and
                        // the last one.
                        topPadding: codeBlocks.reduce((most, block) => Math.max(most, -block.y), 0)
                        bottomPadding: codeBlocks.reduce((most, block) => Math.max(most, block.y + block.height - contentHeight), 0)

                        // The count is the model: a new width does not remake
                        // the cards.
                        Repeater {
                            model: markdown.codeBlocks.length

                            delegate: Rectangle {
                                id: card

                                required property int index
                                readonly property var block: markdown.codeBlocks[index] ?? ({
                                        "language": "",
                                        "x": 0,
                                        "y": 0,
                                        "width": 0,
                                        "height": 0
                                    })
                                // Without a language there is no line of
                                // its own: the plate starts at the code.
                                readonly property real skipped: block.language === "" ? root.codeLabelHeight + root.codePadding / 3 - root.codePadding : 0

                                objectName: "artifactsCodeBackground"
                                x: block.x
                                y: block.y + markdown.topPadding + skipped
                                z: -1
                                width: block.width
                                height: block.height - skipped
                                radius: Roost.theme.radiusControl
                                color: Roost.theme.codeBackground

                                Label {
                                    x: root.codePadding
                                    y: root.codePadding
                                    width: card.width - 2 * root.codePadding
                                    height: root.codeLabelHeight
                                    verticalAlignment: Text.AlignVCenter
                                    visible: card.block.language !== ""
                                    text: card.block.language
                                    elide: Text.ElideRight
                                    font: Roost.theme.metaFont
                                    color: Roost.theme.textSecondary
                                }
                            }
                        }

                        HoverHandler {
                            cursorShape: markdown.hoveredLink !== "" ? Qt.PointingHandCursor : Qt.IBeamCursor
                        }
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
