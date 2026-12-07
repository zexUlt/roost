import QtQml.Models
import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Roost.Api

// The window of the shell (design.md §6): the layout view, which builds the
// panel slots from the tree roost::Shell publishes in `layoutTree`. roost::Shell
// fills the slots and writes the properties below.
ApplicationWindow {
    id: root

    // "connecting", "starting" (roostd is being started by the window),
    // "startFailed" (the start failed; the message says why), "restarting"
    // (the old roostd is being stopped), "connected", "disconnected" or
    // "refused"; written by C++.
    property string connection: "connecting"
    // The reason of the disconnect, or for "refused" the message with the
    // versions and the hint.
    property string connectionMessage: ""
    // Whether the refusal is a version mismatch the window can fix by
    // restarting roostd (there is a launcher); written by C++.
    property bool restartOffered: false
    // For the Plugins page of the settings window: there is a launcher that
    // can restart roostd; a restart the user asked for is stopping the old one
    // or has the new one coming up; why its last start or restart failed.
    // Written by C++.
    property bool daemonRestartable: false
    property bool daemonRestarting: false
    property string daemonFailure: ""
    // Strings: the problems of roostd's plugins, of the panels and of links.
    property var problems: []
    // The problems of the keymap table (keymap.json and the keys of the
    // plugins) but those already among `problems`: roostd's plugin problems
    // hold the keys of its own platform.
    readonly property var keymapOnlyProblems: Roost.keymapProblems.filter(p => problems.indexOf(p) < 0)
    // What the strip shows: `problems`, then keymapOnlyProblems, then the
    // problems of the settings the theme reads (the window's own: other
    // windows have theirs).
    readonly property var shownProblems: problems.concat(keymapOnlyProblems, Roost.theme.settingsProblems.map(p => p.text), shownFontProblem === "" ? [] : [shownFontProblem], Roost.updates.problems)
    // Whether the link of the update line opens the browser. A test turns it
    // off; releaseOpened follows either way.
    property bool opensUrls: true

    // The Retry button of a refused connection.
    signal retryRequested
    // The Restart roostd button of a version mismatch, and the one of the
    // Plugins page of the settings window.
    signal restartRequested
    // The user pressed the link of the update line (design.md §17).
    signal releaseOpened(url page)

    // The items that plugins put in the status bar at the bottom of the window
    // (`contributes.statusItems`), in the order of the bar: a list of
    // {pluginId, id, align, order, item}; written by C++ (roost::StatusItems).
    // The bar is hidden while it is empty.
    property var statusItems: []

    // The panel that the bottom area shows (`contributes.bottomPanels`):
    // {pluginId, id, fullId, title, item}, or null while the area is closed;
    // written by C++ (roost::BottomPanels). `Roost.bottomPanel` is how QML opens
    // and closes it.
    property var bottomPanelCurrent: null

    // The layout tree (see LayoutView.qml), written by C++; null before it.
    property var layoutTree: null
    // The panel types that are lists of sessions (an output `selected` of type
    // SessionRef), written by C++.
    property var listPanelTypes: []
    // The lists of sessions are hidden (collapsed, not closed): the state for
    // a button "Hide list" / "Show list"; the command is `layout.toggleLists`.
    readonly property bool listsHidden: layoutView.listsHidden

    // A slot of the layout view is built; C++ hands it its panel.
    signal slotCreated(var slot)
    // The user finished resizing a split (path, sizes); C++ saves it.
    signal splitResized(var path, var sizes)
    // The user chose a tab of a stack (path, index); C++ saves it.
    signal tabChosen(var path, int index)
    // An edit of the layout (action, args), see LayoutView; C++ applies it.
    signal layoutEdit(string action, var args)
    // The panel types the layout can be split with; written by C++.
    property var panelTypes: []
    // Those of them that have inputs, so links to edit; written by C++.
    property var panelsWithInputs: []
    // There is a layout edit to undo, and an undone one to redo; written by
    // C++.
    property bool canUndo: false
    property bool canRedo: false

    // C++ calls these: the keyboard to a panel after an edit, and the link
    // editor with the state of a panel.
    function focusInstance(instance) {
        layoutView.focusInstance(instance);
    }

    function openLinkEditor(state) {
        layoutView.openLinkEditor(state);
    }

    width: 960
    height: 600
    visible: true
    title: "roost"
    color: Roost.theme.canvas
    // The font of every Qt Quick Controls item below and of the Labels of the
    // panels: they inherit the font of the window, as they do its palette.
    // (A plain Text does not; the panels use Label.)
    font: Roost.theme.uiFont

    // The colours of every Qt Quick Controls item below, the dialogs and the
    // panels' Controls included: they inherit the palette of the window. The
    // Fusion style (roost::SelectControlsStyle) paints with it; the native
    // style of macOS would not. A panel with a dark background of its own
    // sets its own `palette` from the tokens.
    palette {
        window: Roost.theme.windowBackground
        windowText: Roost.theme.windowText
        base: Roost.theme.inputBackground
        text: Roost.theme.windowText
        button: Roost.theme.controlBackground
        buttonText: Roost.theme.windowText
        highlight: Roost.theme.selection
        highlightedText: Roost.theme.textStrong
        placeholderText: Roost.theme.textMuted
        accent: Roost.theme.accent
        toolTipBase: Roost.theme.surface
        toolTipText: Roost.theme.text
        mid: Roost.theme.textMuted
        dark: Roost.theme.textSecondary
    }

    // The keys of the commands as the window's keymap table has them (the
    // source of the palette too): the text of the fixed items of the macOS
    // menu bar and the tooltips of the toolbar buttons of other platforms.
    PaletteModel {
        id: menuModel

        objectName: "menuModel"
    }

    // The items of the commands of plugins.list that declare the menu `menu`
    // (design.md §5, `menu`, `menuGroup`, `menuTitle`), in the Menu `target`
    // of the macOS bar from its item `first` on: their groups with a separator
    // between two, each running its command as a person does (like the
    // palette). The text of an item has the key of the table after a tab,
    // which Qt makes the key equivalent of the native item: macOS shows it in
    // the key column, and the press still comes to KeyMatcher (design.md §16,
    // "Команды окна"). `leading` and `trailing` put a separator between the
    // items and the fixed ones before and after them, while there are items.
    // An Instantiator, as Qt's documentation of Menu has it: the items of a
    // Repeater would go after the fixed items that follow it.
    component MenuItems: Instantiator {
        id: menuItems

        required property Menu target
        property string menu
        property int first: 0
        property bool leading: false
        property bool trailing: false

        objectName: "menuItems:" + menu
        model: PaletteModel {
            menu: menuItems.menu
            leadingSeparator: menuItems.leading
            trailingSeparator: menuItems.trailing
        }
        delegate: DelegateChooser {
            role: "separator"

            DelegateChoice {
                roleValue: true

                MenuSeparator {
                    objectName: "menuSeparator:" + menuItems.menu
                }
            }

            DelegateChoice {
                roleValue: false

                MenuItem {
                    required property string commandId
                    required property string menuText
                    required property var menuPanels

                    objectName: "menuItem:" + commandId
                    text: root.menuItemText(commandId, menuText)
                    enabled: root.commandEnabled(commandId, menuPanels)
                    onTriggered: root.runMenuCommand(commandId)
                }
            }
        }
        onObjectAdded: (index, object) => target.insertItem(first + index, object)
        onObjectRemoved: (index, object) => target.removeItem(object)
    }

    // A fixed item of the macOS bar for a command of the window, with the
    // key of the table in its text as the items of MenuItems have it. With
    // `edit` (copy, paste) a text field with the keyboard does it instead, and
    // the item is enabled for it too.
    component CommandItem: MenuItem {
        required property string commandId
        property string edit: ""

        objectName: "menuItem:" + commandId
        text: {
            menuModel.revision;
            return menuModel.menuTextOf(commandId);
        }
        enabled: {
            menuModel.revision;
            return (edit !== "" && root.editsText()) || root.commandEnabled(commandId, menuModel.menuPanelsOf(commandId));
        }
        onTriggered: edit === "" ? root.runMenuCommand(commandId) : root.editText(edit, commandId)
    }

    // The panel type of the panel that has the keyboard, as KeyMatcher finds
    // it: the nearest PanelSlot above the item with the focus; "" outside one.
    function focusedPanelType() {
        for (let item = root.activeFocusItem; item !== null; item = item.parent) {
            if (item.objectName === "panelSlot") {
                return item.panelType;
            }
        }
        return "";
    }

    // Whether the item of a command does something now: undo and redo while
    // there is an edit for them, a command of some panels (`menuPanels`: all
    // its keys are theirs, as Copy is the terminal's) while one of them has
    // the keyboard (Human Interface Guidelines: disable, do not hide).
    function commandEnabled(command, panels) {
        if (command === "layout.undo") {
            return root.canUndo;
        }
        if (command === "layout.redo") {
            return root.canRedo;
        }
        return panels.length === 0 || panels.indexOf(focusedPanelType()) >= 0;
    }

    // The window that is the key window of the application among the
    // window's own: the item Full Screen names its state.
    function keyWindow() {
        for (const window of [settingsWindow, aboutWindow]) {
            if (window.active) {
                return window;
            }
        }
        return root;
    }

    // The title of the item of a toggle as what it will do now; "" for a
    // command that is no toggle or whose state is not known here (the
    // manifest's `menuTitle` then).
    function toggleTitle(command) {
        switch (command) {
        case "logs.togglePanel":
            return Roost.bottomPanel !== null && Roost.bottomPanel.current === "logs.log" ? "Hide Log" : "Show Log";
        case "layout.toggleLists":
            return root.listsHidden ? "Show Lists" : "Hide Lists";
        case "sessions.toggleCompact":
        case "sessions.toggleArchive":
            {
                // The list the command acts on (LayoutView.listCommand).
                const list = root.listsHidden ? null : layoutView.listOfKeyboard();
                const panel = list === null ? null : list.panel;
                if (panel === null || panel.compact === undefined) {
                    return "";
                }
                if (command === "sessions.toggleCompact") {
                    return panel.compact ? "Expand List" : "Compact List";
                }
                return panel.viewArchive ? "Show Sessions" : "Show Archive";
            }
        }
        return "";
    }

    // The text of the item of a command of MenuItems: `menuText`, with the
    // title of a toggle in place of the declared one.
    function menuItemText(command, text) {
        const toggle = toggleTitle(command);
        if (toggle === "") {
            return text;
        }
        const tab = text.indexOf("\t");
        return toggle + (tab < 0 ? "" : text.slice(tab));
    }

    // What the macOS bar does that Qt Quick Controls cannot: Zoom, Bring All
    // to Front, the list of windows in the Window menu. Nothing elsewhere.
    NativeMenuBar {
        id: nativeMenuBar
    }

    // Qt makes the bar of the window the application's when the window
    // becomes active; the Window menu is the list of windows from then on.
    onActiveChanged: {
        if (active) {
            Qt.callLater(nativeMenuBar.adoptWindowsMenu, "Window");
            Qt.callLater(root.applySettingsKey);
        }
    }

    // The key of the table on the item "Settings…", which Qt has given Cmd+,
    // when it synced the item (NativeMenuBar.setSettingsKey).
    function applySettingsKey() {
        menuModel.revision;
        nativeMenuBar.setSettingsKey(menuModel.menuKeyOf("shell.settings"));
    }

    // Copy, Paste and Select All of the Edit menu. A text field (it has
    // selectAll) with the keyboard does it itself; otherwise Copy and Paste
    // run the command of the terminal, and Select All is disabled.
    function editsText() {
        const item = root.activeFocusItem;
        return item !== null && typeof item.selectAll === "function";
    }

    function editText(method, command) {
        if (editsText()) {
            root.activeFocusItem[method]();
        } else if (command !== "") {
            runMenuCommand(command);
        }
    }

    // Cut and Delete: a text field with the keyboard that has `method`, a
    // selection and may change it (not read-only, not a password field,
    // whose text Qt does not cut).
    function changesSelection(method) {
        const item = root.activeFocusItem;
        return editsText() && typeof item[method] === "function" && typeof item.selectedText === "string" && item.selectedText !== "" && item.readOnly !== true && (item.echoMode === undefined || item.echoMode === TextInput.Normal);
    }

    function deleteSelection() {
        if (changesSelection("remove")) {
            const item = root.activeFocusItem;
            item.remove(item.selectionStart, item.selectionEnd);
        }
    }

    // Runs a command of the menu bar as a person does.
    function runMenuCommand(command) {
        if (Roost.commands !== null) {
            Roost.commands.runByPerson(command);
        }
    }

    // Opens the bug report dialog; macOS calls it from the Help menu and
    // Cmd+Shift+B (the command shell.reportBug), other platforms from the
    // toolbar button.
    function reportBug() {
        bugReportDialog.open();
    }

    // Opens the command palette; macOS calls it from the View menu, other
    // platforms from the toolbar button, and both from the command
    // shell.palette.
    function openPalette() {
        commandPalette.open();
    }

    // Shows the settings window, or raises it; macOS calls it from the
    // "Settings…" item of the menu bar (the native menu puts it in the
    // application menu) and Cmd+, (the command shell.settings), other
    // platforms from the toolbar button. `target` is the args of the command
    // (SettingsWindow.open): the category to open on.
    function openSettings(target) {
        settingsWindow.open(target);
    }

    // Shows the "About roost" window, or raises it; macOS calls it from the
    // first item of the roost menu (the native menu puts an item whose text
    // starts with "About" in the application menu), other platforms from the
    // toolbar button, and both from the command shell.about.
    function openAbout() {
        aboutWindow.open();
    }

    // The limits of settings.terminalFont.size: MIN_FONT_SIZE and MAX_FONT_SIZE
    // of src/core/theme_source.hpp (a test holds the two in step).
    readonly property real minFontSize: 6
    readonly property real maxFontSize: 72
    // Why the last font command did nothing, and the size it was about: the
    // strip shows it until the size becomes another one, from anywhere (the
    // next key, the Settings field, another window), and it does not come back
    // when the size returns.
    property string fontProblem: ""
    property real fontProblemAt: 0
    readonly property string shownFontProblem: fontProblem
    // The size the last font key wrote, until the theme shows it (-1: none).
    // The theme follows a write through roostd and store.changed, so a second
    // key within that round trip would step from the old size and write the
    // same value; it steps from this one.
    property real expectedFontSize: -1
    readonly property real terminalFontSize: Roost.theme.terminalFont.pointSize

    onTerminalFontSizeChanged: {
        if (terminalFontSize === expectedFontSize) {
            expectedFontSize = -1;
        }
        if (terminalFontSize !== fontProblemAt) {
            fontProblem = "";
        }
    }

    // The commands terminal.fontBigger, terminal.fontSmaller (the manifest of
    // the plugin `terminal`): the size of the terminal font by `step` within
    // the limits, written as the Settings field writes it, one store.patch of
    // {terminalFont: {size}}; every window follows through store.changed. At a
    // limit nothing is written and the strip says why.
    function changeFontSize(step) {
        const current = expectedFontSize >= 0 ? expectedFontSize : terminalFontSize;
        const next = Math.max(minFontSize, Math.min(maxFontSize, current + step));
        if (next === current) {
            refuseFont(step > 0 ? "Terminal font size is already at the maximum (" + maxFontSize + ")" : "Terminal font size is already at the minimum (" + minFontSize + ")", current);
            return;
        }
        expectedFontSize = next;
        patchFontSize(next, false);
    }

    // The command terminal.fontDefault: removes `size` from terminalFont, and
    // with it the object when `size` was its last key (as an empty Settings
    // field does).
    function resetFontSize() {
        if (Roost.store === null) {
            return;
        }
        Roost.store.get("settings", (err, result) => {
            if (err) {
                refuseFont("Terminal font size was not reset: " + (err.message ?? err));
                return;
            }
            const font = result.document.terminalFont;
            if (typeof font !== "object" || font === null || !("size" in font)) {
                return;
            }
            const others = Object.keys(font).filter(k => k !== "size");
            expectedFontSize = -1;
            patchFontSize(null, others.length === 0);
        });
    }

    // Writes the size; null removes it, and `dropObject` the object with it.
    function patchFontSize(size, dropObject) {
        if (Roost.store === null) {
            return;
        }
        const patch = {
            "terminalFont": dropObject ? null : {
                "size": size
            }
        };
        Roost.store.patch("settings", patch, err => {
            if (err) {
                expectedFontSize = -1;
                refuseFont("Terminal font size was not saved: " + (err.message ?? err));
            }
        });
    }

    function refuseFont(text, at = terminalFontSize) {
        fontProblem = text;
        fontProblemAt = at;
    }

    // The window is no smaller than its layout: no panel goes out of it. The
    // column adds the margins of the layout and the rows above and below it.
    minimumWidth: column.Layout.minimumWidth
    minimumHeight: column.Layout.minimumHeight

    ColumnLayout {
        id: column

        anchors.fill: parent
        spacing: 0

        // The menu bar only where Qt Quick Controls makes it native (macOS):
        // elsewhere MenuBar would draw a bar inside the window. Help → "Report a
        // Bug…" is there instead of the toolbar button. It is the first row of
        // the column, so that it takes room of its own and does not lie over
        // the banner. Where Qt makes the bar native it sets the height of the
        // MenuBar to 0 (QQuickMenuBarPrivate::createNativeMenuBar) and leaves
        // its implicit height above 0; Qt Quick Controls has no public flag
        // for it, so `nativeBar` is decided once, when the bar is created. The
        // row is the implicit height of the bar, so that it follows the bar
        // when the bar grows (a larger interface font), and 0 for the native
        // one: the row cannot follow `item.height`, which the Loader itself
        // sets from the row and which then keeps its first value.
        // The item "Settings…" has no role in Qt Quick Controls;
        // the Cocoa menu takes it for the application's settings by its text
        // ("Setting", "Preferences", ...) and moves it to the application menu.
        // Likewise "About roost" (a text that starts with "About"; not verified
        // on a live window).
        Loader {
            objectName: "menuBarLoader"
            active: Qt.platform.os === "osx"
            visible: active
            Layout.fillWidth: true
            Layout.preferredHeight: item === null || nativeBar ? 0 : item.implicitHeight
            property bool nativeBar: false
            // Decides `nativeBar` from the bar as Qt has just made it. A function
            // of its own so that the test can call it after setting the height.
            function detectNative() {
                nativeBar = item !== null && item.height === 0 && item.implicitHeight > 0;
            }
            onLoaded: detectNative()
            // The menus in the order of the Human Interface Guidelines; Qt
            // adds Quit (Cmd+Q) and the system's items to the application
            // menu, AppKit its items to Edit and the list of windows to Window.
            sourceComponent: MenuBar {
                // The window's own commands are fixed items, so that they
                // work without roostd (no plugins.list); the rest is built
                // from plugins.list.
                Menu {
                    objectName: "menu:roost"
                    title: "roost"

                    CommandItem {
                        objectName: "aboutMenuItem"
                        commandId: "shell.about"
                    }

                    CommandItem {
                        objectName: "settingsMenuItem"
                        commandId: "shell.settings"
                        // Qt syncs the native item with the text, and its key
                        // with it.
                        onTextChanged: Qt.callLater(root.applySettingsKey)
                    }
                }

                // The File menu of the application: what it makes and what
                // it does to a session, as Terminal and iTerm2 have it.
                Menu {
                    id: sessionMenu

                    objectName: "menu:Session"
                    title: "Session"

                    MenuItems {
                        target: sessionMenu
                        menu: "Session"
                    }
                }

                Menu {
                    id: editMenu

                    objectName: "menu:Edit"
                    title: "Edit"

                    MenuItems {
                        target: editMenu
                        menu: "Edit"
                        trailing: true
                    }

                    // With a key after the tab Cocoa gives these no role of
                    // the system (detectMenuRole matches the whole text): the
                    // window does them, editText. Cut and Delete are a text
                    // field's only, with a selection it may change: the
                    // terminal has no cut, and Delete would be the archive of
                    // the list.
                    MenuItem {
                        objectName: "cutMenuItem"
                        text: "Cut\t⌘X"
                        enabled: root.changesSelection("cut")
                        onTriggered: root.editText("cut", "")
                    }

                    CommandItem {
                        objectName: "copyMenuItem"
                        commandId: "terminal.copy"
                        edit: "copy"
                    }

                    CommandItem {
                        objectName: "pasteMenuItem"
                        commandId: "terminal.paste"
                        edit: "paste"
                    }

                    MenuItem {
                        objectName: "deleteMenuItem"
                        text: "Delete"
                        enabled: root.changesSelection("remove")
                        onTriggered: root.deleteSelection()
                    }

                    MenuItem {
                        objectName: "selectAllMenuItem"
                        text: "Select All\t\u2318A"
                        enabled: root.editsText()
                        onTriggered: root.editText("selectAll", "")
                    }
                }

                Menu {
                    id: viewMenu

                    objectName: "menu:View"
                    title: "View"

                    CommandItem {
                        objectName: "paletteMenuItem"
                        commandId: "shell.palette"
                    }

                    MenuItems {
                        target: viewMenu
                        menu: "View"
                        first: 1
                        leading: true
                        trailing: true
                    }

                    // Control-Command-F, as every Mac application has it; the
                    // key window, as Minimize and Zoom (Qt's full screen is
                    // AppKit's on macOS).
                    MenuItem {
                        objectName: "fullScreenMenuItem"
                        text: (root.keyWindow().visibility === Window.FullScreen ? "Exit Full Screen" : "Enter Full Screen") + "\t\u2303\u2318F"
                        onTriggered: {
                            const window = root.keyWindow();
                            if (window.visibility === Window.FullScreen) {
                                window.showNormal();
                            } else {
                                window.showFullScreen();
                            }
                        }
                    }
                }

                Menu {
                    id: windowMenu

                    objectName: "menu:Window"
                    title: "Window"

                    MenuItem {
                        objectName: "minimizeMenuItem"
                        text: "Minimize\t\u2318M"
                        onTriggered: nativeMenuBar.minimize()
                    }

                    MenuItem {
                        objectName: "zoomMenuItem"
                        text: "Zoom"
                        onTriggered: nativeMenuBar.zoom()
                    }

                    MenuItems {
                        target: windowMenu
                        menu: "Window"
                        first: 2
                        leading: true
                        trailing: true
                    }

                    // The last item of ours: AppKit lists the windows after
                    // it, and the items of MenuItems are put before it.
                    MenuItem {
                        objectName: "bringAllToFrontMenuItem"
                        text: "Bring All to Front"
                        onTriggered: nativeMenuBar.bringAllToFront()
                    }
                }

                Menu {
                    id: helpMenu

                    objectName: "menu:Help"
                    title: "Help"

                    CommandItem {
                        objectName: "reportBugMenuItem"
                        commandId: "shell.reportBug"
                    }

                    MenuItems {
                        target: helpMenu
                        menu: "Help"
                        first: 1
                        leading: true
                    }
                }
            }
        }

        // Not on macOS: there the action is in the native menu bar. A `surface`
        // bar with a hairline of `line` under it (derived, no mockup:
        // design.md §18).
        ToolBar {
            objectName: "toolBar"
            visible: Qt.platform.os !== "osx"
            Layout.fillWidth: true
            // The room of the focus ring of a button, which lies outside it
            // with a gap of 2 px: the edge of the window and the next item of
            // the column must not cut it. The bottom has the hairline too.
            leftPadding: 2 + Roost.theme.cursorRingWidth
            rightPadding: 2 + Roost.theme.cursorRingWidth
            topPadding: 2 + Roost.theme.cursorRingWidth
            bottomPadding: 3 + Roost.theme.cursorRingWidth
            background: Item {
                Rectangle {
                    anchors.fill: parent
                    color: Roost.theme.surface
                }

                Rectangle {
                    anchors.left: parent.left
                    anchors.right: parent.right
                    anchors.bottom: parent.bottom
                    height: 1
                    color: Roost.theme.line
                }
            }

            RowLayout {
                anchors.fill: parent

                Item {
                    Layout.fillWidth: true
                }

                // The tooltip of each button is the key of its command in the
                // table, if it has one on this platform.
                ToolbarButton {
                    objectName: "paletteButton"
                    text: "Command Palette…"
                    key: {
                        menuModel.revision;
                        return menuModel.keyOf("shell.palette");
                    }
                    onClicked: root.openPalette()
                }

                ToolbarButton {
                    objectName: "settingsButton"
                    text: "Settings…"
                    key: {
                        menuModel.revision;
                        return menuModel.keyOf("shell.settings");
                    }
                    onClicked: root.openSettings()
                }

                ToolbarButton {
                    objectName: "reportBugButton"
                    text: "Report a Bug…"
                    key: {
                        menuModel.revision;
                        return menuModel.keyOf("shell.reportBug");
                    }
                    onClicked: root.reportBug()
                }

                ToolbarButton {
                    objectName: "aboutButton"
                    text: "About…"
                    key: {
                        menuModel.revision;
                        return menuModel.keyOf("shell.about");
                    }
                    onClicked: root.openAbout()
                }
            }
        }

        Rectangle {
            id: banner

            objectName: "connectionBanner"
            Layout.fillWidth: true
            visible: root.connection !== "connected"
            implicitHeight: bannerRow.implicitHeight + 16
            color: root.connection === "refused" ? Roost.theme.bannerRefusedBackground : Roost.theme.bannerBackground

            RowLayout {
                id: bannerRow

                anchors.fill: parent
                anchors.margins: 8
                spacing: 12

                Label {
                    objectName: "connectionText"
                    Layout.fillWidth: true
                    wrapMode: Text.Wrap
                    // A failure is in the colour of the error, the rest waits
                    // for the user: `bannerText`, `attention` by default
                    // (derived, no mockup).
                    color: root.connection === "refused" || root.connection === "startFailed" ? Roost.theme.error : Roost.theme.bannerText
                    text: {
                        switch (root.connection) {
                        case "connecting":
                            return "Connecting to roostd...";
                        case "starting":
                            return "Starting roostd…";
                        case "restarting":
                            return "Restarting roostd…";
                        case "startFailed":
                        case "refused":
                            return root.connectionMessage;
                        default:
                            return "Disconnected from roostd, reconnecting. " + root.connectionMessage;
                        }
                    }
                    // Heard when the banner says something new, as the
                    // warning of the key dialog is: a failure at once, the
                    // progress of a start or a reconnect politely. The text
                    // also changes while the window is connected, and the
                    // banner is then not shown. What it says when the window is
                    // made is not news: it is read from the screen.
                    property bool announcing: false

                    Component.onCompleted: announcing = true
                    onTextChanged: shown => {
                        if (announcing && root.connection !== "connected" && shown !== "") {
                            Accessible.announce(shown, root.connection === "refused" || root.connection === "startFailed" ? Accessible.Assertive : Accessible.Polite);
                        }
                    }
                }

                FormButton {
                    objectName: "retryButton"
                    visible: root.connection === "refused"
                    text: "Retry"
                    onClicked: root.retryRequested()
                }

                FormButton {
                    id: bannerRestartButton

                    objectName: "restartButton"
                    // A click leaves the keyboard in the panel on every
                    // platform (on Linux a button takes it on click by
                    // default); Tab still reaches the button.
                    focusPolicy: Qt.TabFocus
                    visible: root.connection === "refused" && root.restartOffered
                    text: "Restart roostd"
                    onClicked: restartDialog.ask(bannerRestartButton)
                }
            }
        }

        // A newer release is out: an offer, not a problem (design.md §17).
        Rectangle {
            id: updateStrip

            objectName: "updateStrip"
            Layout.fillWidth: true
            // An install in work keeps the strip, whatever the offer or the
            // setting says meanwhile; the setting is followed once it ends.
            visible: Roost.updates.available !== "" || Roost.updates.installBusy
            implicitHeight: updateRow.implicitHeight + 8
            color: Roost.theme.controlBackground

            // The error of an install is heard once, when it comes: here and
            // not in UpdateStatus, which the strip and the Updates page both
            // show (two windows would say it twice, and the strip would say it
            // after it was dismissed). The offer and the progress are not heard
            // (a share every percent would talk over the reader). `heard` is
            // the error that was said; an install that starts clears the error
            // in Roost.updates, so the same failure again is a new one.
            property string heard: ""

            function announceInstallError() {
                const updates = Roost.updates;
                const failed = updates.installState !== "installing" && !updates.installBusy && updates.installError !== "";
                const error = failed ? updates.installError : "";
                if (error !== "" && error !== heard) {
                    Accessible.announce(error, Accessible.Assertive);
                }
                heard = error;
            }

            // An error that the window was made with is not news.
            Component.onCompleted: heard = Roost.updates.installError

            Connections {
                target: Roost.updates

                function onChanged() {
                    updateStrip.announceInstallError();
                }
            }

            RowLayout {
                id: updateRow

                anchors.fill: parent
                anchors.margins: 4
                spacing: 8

                UpdateStatus {
                    objectName: "updateText"

                    Layout.fillWidth: true
                }

                FormButton {
                    objectName: "updateInstallButton"
                    primary: true
                    visible: Roost.updates.canInstall
                    // Not off while the install runs: a press then asks for
                    // nothing (install), and the button keeps the keyboard
                    // focus a disabled one would lose.
                    text: "Install and restart"
                    onClicked: Roost.updates.install()
                }

                FormButton {
                    objectName: "updateLinkButton"
                    visible: Roost.updates.url !== ""
                    flat: true
                    text: "Release page"
                    onClicked: {
                        const page = Roost.updates.url;
                        root.releaseOpened(page);
                        if (root.opensUrls) {
                            Qt.openUrlExternally(page);
                        }
                    }
                }

                FormButton {
                    objectName: "updateDismissButton"
                    flat: true
                    enabled: !Roost.updates.installBusy
                    text: "Dismiss"
                    onClicked: Roost.updates.dismiss()
                }
            }
        }

        LayoutView {
            id: layoutView

            objectName: "layoutView"
            // The margin of the window: the room of the cards and of the ring.
            Layout.margins: Roost.theme.windowMargin
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.verticalStretchFactor: 1
            Layout.minimumWidth: layoutView.minimumWidth
            Layout.minimumHeight: layoutView.minimumHeight
            tree: root.layoutTree
            listTypes: root.listPanelTypes
            bottomArea: bottomPanelArea
            onSlotCreated: slot => root.slotCreated(slot)
            onSplitResized: (path, sizes) => root.splitResized(path, sizes)
            onTabChosen: (path, index) => root.tabChosen(path, index)
            panelTypes: root.panelTypes
            panelsWithInputs: root.panelsWithInputs
            canUndo: root.canUndo
            onLayoutEdit: (action, args) => root.layoutEdit(action, args)
        }

        // Under the layout, hidden by default: the panel that a plugin
        // contributes (`contributes.bottomPanels`) and `Roost.bottomPanel`
        // shows.
        BottomPanelArea {
            id: bottomPanelArea

            objectName: "bottomPanelArea"
            above: layoutView
            panel: root.bottomPanelCurrent
            onCloseRequested: Roost.bottomPanel.close()
            // The panel that had the keyboard is gone from the window: the
            // layout takes it back (it leaves a keyboard that is elsewhere).
            onPanelItemChanged: Qt.callLater(layoutView.returnKeyboard)
        }

        Rectangle {
            id: problemsStrip

            objectName: "problemsStrip"
            Layout.fillWidth: true
            visible: root.shownProblems.length > 0
            implicitHeight: Math.min(problemsList.contentHeight, 96) + 8
            color: Roost.theme.problemsBackground

            // The problems that the assistive technology has been told of: a
            // text is announced once in the life of the window. The list is
            // built again for each change, and goes empty for a moment when
            // roostd reconnects (its plugin problems come with the new
            // plugins.list), so a text that was absent once is not news when
            // it is back; one text twice in the list is said once.
            property var announced: []

            function announceNew() {
                const fresh = [];
                for (const problem of root.shownProblems) {
                    if (announced.indexOf(problem) < 0 && fresh.indexOf(problem) < 0) {
                        fresh.push(problem);
                    }
                }
                for (const problem of fresh) {
                    Accessible.announce(problem, Accessible.Assertive);
                }
                announced = announced.concat(fresh);
            }

            Component.onCompleted: announceNew()

            Connections {
                target: root

                function onShownProblemsChanged() {
                    problemsStrip.announceNew();
                }
            }

            ListView {
                id: problemsList

                anchors.fill: parent
                anchors.margins: 4
                clip: true
                model: root.shownProblems
                delegate: Label {
                    required property string modelData

                    width: ListView.view.width
                    text: modelData
                    color: Roost.theme.problemsText
                    elide: Text.ElideRight
                }
            }
        }

        // The last row, on both platforms: what plugins contribute
        // (`contributes.statusItems`). Hidden while there is none.
        StatusBar {
            objectName: "statusBar"
            items: root.statusItems
        }
    }

    // The commands of the window (the manifest of the built-in plugin `shell`
    // declares them and gives them keys; the matcher runs them, key and
    // palette alike). Not Shortcuts while the table is there: Qt tries a
    // Shortcut before the key press reaches the matcher, so a key that is
    // both would never be looked up in the table (the two Shortcuts below
    // are on only without a table).
    //
    // shell.focusList, Ctrl+\ (the physical Control key) by default: moves the
    // keyboard to the list from anywhere, the terminal included: the list that
    // feeds the panel that has it, or the first list. Not a toggle: in the list
    // it does nothing. shell.reportBug, Cmd+Shift+B on macOS only:
    // on Linux Ctrl+Shift+B must reach the program in the terminal.
    // shell.palette, Ctrl+Shift+P (Cmd+Shift+P on macOS): the command palette.
    // `Roost.commands` is null in a window that has no API (some tests).
    Component.onCompleted: {
        if (Roost.commands !== null) {
            Roost.commands.registerCommand("shell.focusList", layoutView.guarded(() => layoutView.focusList()));
            Roost.commands.registerCommand("shell.reportBug", () => root.reportBug());
            Roost.commands.registerCommand("shell.palette", () => root.openPalette());
            Roost.commands.registerCommand("shell.settings", args => root.openSettings(args));
            Roost.commands.registerCommand("shell.about", () => root.openAbout());
            Roost.commands.registerCommand("terminal.fontBigger", () => root.changeFontSize(1));
            Roost.commands.registerCommand("terminal.fontSmaller", () => root.changeFontSize(-1));
            Roost.commands.registerCommand("terminal.fontDefault", () => root.resetFontSize());
        }
    }

    // The same two keys while the window has no keymap table (before roostd
    // has answered keymap.get, roostd down or crashed): the bug report must be
    // reachable exactly when roostd is broken, and a key that moves the
    // keyboard to the list is the way out of a panel. While the table is
    // there, they are off: the key is then an entry of the table, and an
    // enabled Shortcut would take it before the matcher (a double run, and no
    // way for keymap.json to change it). Ctrl is the physical Control key;
    // Qt's Ctrl is Command on macOS.
    Shortcut {
        enabled: !Roost.keymapLoaded
        context: Qt.WindowShortcut
        sequence: Qt.platform.os === "osx" ? "Meta+\\" : "Ctrl+\\"
        onActivated: layoutView.focusList()
    }

    Shortcut {
        enabled: Qt.platform.os === "osx" && !Roost.keymapLoaded
        context: Qt.WindowShortcut
        sequence: "Ctrl+Shift+B"
        onActivated: root.reportBug()
    }

    BugReportDialog {
        id: bugReportDialog

        window: root
    }

    CommandPalette {
        id: commandPalette
    }

    RestartDialog {
        id: restartDialog

        needed: root.connection === "refused" && root.restartOffered
        onRestartConfirmed: root.restartRequested()
        onKeyboardLost: Qt.callLater(layoutView.returnKeyboard)
    }

    SettingsWindow {
        id: settingsWindow

        restartable: root.daemonRestartable
        restarting: root.daemonRestarting
        restartFailure: root.daemonFailure
        onRestartRequested: root.restartRequested()
    }

    AboutWindow {
        id: aboutWindow
    }
}
