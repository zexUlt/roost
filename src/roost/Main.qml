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
    // Commands the window cannot run: out of the palette and of the Keys page.
    readonly property var hiddenCommands: daemonRestartable ? [] : ["shell.restartDaemon"]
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
    // Whether the top strip shows the buttons of the window (Settings…, Report
    // a Bug…, About…): everywhere but on macOS, whose menu bar holds them. A
    // test turns them on to check the strip as Linux has it.
    property bool toolButtons: Qt.platform.os !== "osx"
    // The room round a control of the top strip for its focus ring, which lies
    // outside with a gap of 2 px: the edge of the window must not cut it.
    readonly property int ringRoom: 2 + Roost.theme.cursorRingWidth
    // Whether the top strip is in the title bar (macOS only).
    readonly property bool titleBarStrip: Qt.platform.os === "osx"
    // The right edge of the traffic lights as AppKit has laid them out
    // (TitleBar.buttonsRight), 0 until it is known; measureTitleBar sets it.
    property real trafficLightsRight: 0
    // Whether the strip keeps the room for the traffic lights; a test turns it
    // off, with toolButtons on, to check the strip as Linux has it (the
    // buttons and the field do not fit beside the traffic lights at the least
    // width, and macOS never shows them together).
    property bool trafficLightsReserved: true
    // The room the traffic lights take at the left of the window, with a gap
    // after them; the safe area has no left margin for them, so 78 is the
    // least. None in full screen, where the bar is not over the strip.
    readonly property real trafficLightsRoom: titleBarStrip && trafficLightsReserved && visibility !== Window.FullScreen ? Math.max(78, trafficLightsRight + 12) : 0
    // Whether the link of the update line opens the browser. A test turns it
    // off; releaseOpened follows either way.
    property bool opensUrls: true

    // Whether roostd refused to start and is not started again until Retry.
    property bool startGivenUp: false

    // The Retry button of a refused connection and of a given up start.
    signal retryRequested
    // The Restart roostd button of a version mismatch, and the one of the
    // Plugins page of the settings window.
    signal restartRequested
    // The user pressed the link of the update line (design.md §17).
    signal releaseOpened(url page)

    // The items that plugins put in the status bar at the bottom of the window
    // (`contributes.statusItems`), in the order of the bar: a list of
    // {pluginId, id, align, order, item}; written by C++ (roost::StatusItems).
    property var statusItems: []

    // The command of the shell of the shell area, a list, or null for the
    // login shell of roostd (ShellArea.qml). Tests set it.
    property var shellCommand: null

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
    // The panel types that show data of a session beside its terminal (the key
    // `companion` in the manifest), written by C++.
    property var companionPanelTypes: []
    // The ids of the agents that have a chat (the capability `chat`), written
    // by C++: a slot with a chat panel shows it for their sessions.
    property var chatAgents: []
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
    // Their names, id -> title of the manifest; written by C++.
    property var panelTypeTitles: ({})
    // Those of them whose plugin is experimental; written by C++.
    property var experimentalPanelTypes: []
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
    // macOS only: the client area covers the title bar and the title
    // bar has no background, so the top strip with the field lies in it.
    // Qt::ExpandedClientAreaHint / Qt::NoTitleBarBackgroundHint, since Qt 6.9.
    flags: root.titleBarStrip ? (Qt.Window | Qt.ExpandedClientAreaHint | Qt.NoTitleBarBackgroundHint) : Qt.Window
    // macOS only: ApplicationWindow pads its content by the safe area
    // of the window since Qt 6.9 (topPadding defaults to SafeArea.margins.top,
    // qquickapplicationwindow.cpp), and with the hint the bar is in that
    // area: the column would start under the bar. It starts at the top
    // instead, and the strip, its first row, is as high as the bar. Elsewhere
    // the default binding of Qt stays.
    Binding {
        target: root
        property: "topPadding"
        value: 0
        when: root.titleBarStrip
    }

    // The empty part of the strip is the title bar: a press there drags the
    // window, a double click does what System Settings says for a title bar.
    // TitleBar takes such presses from AppKit before Qt sees them; the field
    // and the buttons take their own.
    TitleBar {
        id: titleBar

        objectName: "titleBar"
        strip: root.titleBarStrip ? toolBar : null
        // The palette's card too: its input row lies over the strip, wider
        // than the field in a narrow window.
        controls: [field, buttons, commandPalette.contentItem]
        // Qt does not see a taken press, so the palette would stay open on
        // it: it closes as it does on a press outside (CommandPalette.qml).
        onPressed: commandPalette.close()
    }

    // Hides the system text of the title over the strip and reads where the
    // traffic lights are, once the native window is there and again after
    // full screen, which lays the bar out anew.
    function measureTitleBar() {
        if (!titleBarStrip || !visible)
            return;
        titleBar.hideTitle(root);
        trafficLightsRight = titleBar.buttonsRight(root);
    }
    onVisibleChanged: Qt.callLater(measureTitleBar)
    onVisibilityChanged: Qt.callLater(measureTitleBar)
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
                    text: nativeMenuBar.withoutRole(root.menuItemText(commandId, menuText))
                    enabled: root.commandEnabled(commandId, menuPanels)
                    onTriggered: root.runMenuCommand(commandId)
                }
            }
        }
        onObjectAdded: (index, object) => {
            target.insertItem(first + index, object);
            root.syncNativeMenu(target);
        }
        onObjectRemoved: (index, object) => target.removeItem(object)
    }

    // Gives every native item of `menu` the state of its item. Qt syncs a
    // native item with its MenuItem when the MenuItem changes, but not when
    // Menu.insertItem puts it into a menu that is native already
    // (QQuickMenuPrivate::maybeCreateAndInsertNativeItem, qquickmenu.cpp): the
    // items of MenuItems would stay without their text and key, and their
    // separators would be empty items. A removal syncs every item of the menu
    // (QQuickMenuPrivate::removeNativeItem calls syncWithNativeMenu), so an
    // empty item is put in and taken out again; on a bar that is not native
    // (offscreen) that changes nothing.
    function syncNativeMenu(menu) {
        const item = menuSyncItem.createObject(null);
        menu.addItem(item);
        menu.removeItem(item);
    }

    Component {
        id: menuSyncItem

        MenuItem {}
    }

    // A fixed item of the macOS bar for a command of the window, with the
    // key of the table in its text as the items of MenuItems have it. With
    // `edit` (copy, paste) a text field with the keyboard does it instead, and
    // the item is enabled for it too. `applicationMenu`: the item is one that
    // Qt moves to the application menu by its text (About, Settings);
    // no other item may be moved (NativeMenuBar.withoutRole).
    component CommandItem: MenuItem {
        required property string commandId
        property string edit: ""
        property bool applicationMenu: false

        objectName: "menuItem:" + commandId
        text: {
            menuModel.revision;
            const text = menuModel.menuTextOf(commandId);
            return applicationMenu ? text : nativeMenuBar.withoutRole(text);
        }
        enabled: {
            menuModel.revision;
            return (edit !== "" && root.editsText()) || root.commandEnabled(commandId, menuModel.menuPanelsOf(commandId));
        }
        onTriggered: edit === "" ? root.runMenuCommand(commandId) : root.editText(edit, commandId)
    }

    // Copy and paste are the terminal's: the shell area's one when it has the
    // keyboard (TerminalPanel declines then), else not ours. Registered at the
    // first opening of the area, not with the other commands: a window that
    // never shows the shell has no local handler, and then the key is not sent
    // to roostd and the terminal copies by itself (shell_commands_test).
    property bool shellClipboardRegistered: false

    function registerShellClipboard() {
        if (shellClipboardRegistered || Roost.commands === null) {
            return;
        }
        shellClipboardRegistered = true;
        Roost.commands.registerCommand("terminal.copy", () => shellArea.terminal.activeFocus ? shellArea.terminal.copy() : Roost.commands.decline);
        Roost.commands.registerCommand("terminal.paste", () => shellArea.terminal.activeFocus ? shellArea.terminal.pasteClipboard() : Roost.commands.decline);
    }

    // The command terminal.toggleShell: a closed area opens and the shell has
    // the keyboard (as a click on the button of the status bar does); an open
    // one with the keyboard elsewhere gives it the keyboard; with the keyboard
    // in the shell it closes and the layout has it back.
    function toggleShell() {
        if (shellArea.open && !shellArea.terminal.activeFocus) {
            shellArea.terminal.forceActiveFocus();
        } else {
            shellArea.toggle();
        }
    }

    // The keyboard was in the area as it closed or the shell went: the panel of
    // the layout that had it last takes it.
    function leaveShell() {
        if (shellArea.terminal.activeFocus && !shellArea.open) {
            if (layoutView.lastFocused !== "") {
                layoutView.focusInstance(layoutView.lastFocused);
            } else {
                layoutView.returnKeyboard();
            }
        }
    }

    // The directory a new shell starts in: the one of the session that the
    // keyboard is on (a terminal's session, a list's chosen one), else of the
    // chosen one of the first list; "" (the home directory) without any.
    function shellDirectory() {
        let holder = layoutView.slotWithKeyboard();
        if (holder === null && layoutView.lastFocused !== "") {
            holder = layoutView.slotOf(layoutView.lastFocused);
        }
        const panel = holder !== null ? holder.shownPanel : null;
        let ref = panel !== null ? (panel.session ?? panel.selected ?? null) : null;
        // A shell panel starts the next one where it was started.
        if (!ref && panel !== null && typeof panel.cwd === "string") {
            return panel.cwd;
        }
        if (!ref) {
            const list = layoutView.listOfKeyboard();
            ref = list !== null && list.panel !== null ? (list.panel.selected ?? null) : null;
        }
        return layoutView.sessionDirectory(ref);
    }

    // The panel type of the panel that has the keyboard, as KeyMatcher finds
    // it: the nearest PanelSlot above the item with the focus; "" outside one.
    function focusedPanelType() {
        for (let item = root.activeFocusItem; item !== null; item = item.parent) {
            if (item.objectName === "panelSlot" || item.objectName === "shellPanel") {
                // A slot says what it shows (a chat in place of the terminal).
                return item.shownType ?? item.panelType;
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
        case "terminal.toggleShell":
            // The key hides the area only from the shell; elsewhere it moves the keyboard in (toggleShell).
            return shellArea.open && shellArea.terminal.activeFocus ? "Hide Shell" : "Show Shell";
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
        nativeMenuBar.setSettingsKey(menuModel.menuKeyOf("shell.settings"));
    }

    // The item with the keyboard in the key window (keyWindow): the Edit menu
    // acts there, in the settings window as in this one.
    function editItem() {
        return root.keyWindow().activeFocusItem;
    }

    // Copy, Paste and Select All of the Edit menu. A text field with the
    // keyboard does it itself: an item with copy, paste and selectAll, the
    // methods the items call (a ComboBox has selectAll only); otherwise Copy
    // and Paste run the command of the terminal, and Select All is disabled.
    function editsText() {
        const item = editItem();
        return item !== null && typeof item.copy === "function" && typeof item.paste === "function" && typeof item.selectAll === "function";
    }

    function editText(method, command) {
        const item = editItem();
        if (editsText() && typeof item[method] === "function") {
            // A field that does more than text on Paste (the input of the chat
            // takes a picture) says so with pasteFromMenu.
            if (method === "paste" && typeof item.pasteFromMenu === "function") {
                item.pasteFromMenu();
            } else {
                item[method]();
            }
        } else if (command !== "") {
            runMenuCommand(command);
        }
    }

    // Cut and Delete: a text field with the keyboard that has `method`, a
    // selection and may change it (not read-only, not a password field,
    // whose text Qt does not cut).
    function changesSelection(method) {
        const item = editItem();
        return editsText() && typeof item[method] === "function" && typeof item.selectedText === "string" && item.selectedText !== "" && item.readOnly !== true && (item.echoMode === undefined || item.echoMode === TextInput.Normal);
    }

    function deleteSelection() {
        if (changesSelection("remove")) {
            const item = editItem();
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

    // Opens the command palette with ">" typed, so that it lists the commands;
    // macOS calls it from the View menu, and all platforms from the command
    // shell.palette (the key of the palette).
    function openPalette() {
        commandPalette.initialText = ">";
        commandPalette.open();
    }

    // Opens the palette with nothing typed, so that it searches the sessions;
    // the field in the top strip (CommandCenter.qml) calls it.
    function openSessionSearch() {
        commandPalette.initialText = "";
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
        // An item has no role in Qt Quick Controls: the Cocoa menu takes the
        // role from the text and moves the item to the application menu
        // (qcocoamenuitem.mm, detectMenuRole). "Settings…" ("Setting") and
        // "About roost" ("About") go there so; every other text that is not
        // fixed here (a command's, a toggle's, Full Screen's) goes through
        // NativeMenuBar.withoutRole, so that no other item goes (a plugin's
        // "Options…", "Exit Full Screen" into Quit). The fixed ones match
        // nothing ("Cut" and "Select All" have a key after the tab).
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
                        applicationMenu: true
                    }

                    CommandItem {
                        objectName: "settingsMenuItem"
                        commandId: "shell.settings"
                        applicationMenu: true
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
                        text: nativeMenuBar.withoutRole((root.keyWindow().visibility === Window.FullScreen ? "Exit Full Screen" : "Enter Full Screen") + "\t\u2303\u2318F")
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

        // The top strip of the window: the field of the palette (CommandCenter.qml,
        // on every platform) and the buttons of the window on the right, not
        // on macOS: there the actions are in the native menu bar, and the
        // strip has the field only, a thin one. A `surface` bar with a
        // hairline of `line` under it (derived, no mockup: design.md §18).
        ToolBar {
            id: toolBar

            objectName: "toolBar"
            Layout.fillWidth: true
            // The room of the focus ring of a button, which lies outside it
            // with a gap of 2 px: the edge of the window and the next item of
            // the column must not cut it. The bottom has the hairline too.
            leftPadding: root.ringRoom
            rightPadding: root.ringRoom
            topPadding: root.ringRoom
            bottomPadding: 1 + root.ringRoom
            // The window is no narrower than the strip needs: the field at its
            // narrowest and the buttons (#692), so that none is out of it.
            readonly property real leastWidth: leftPadding + rightPadding + strip.leftRoom + strip.narrowest + strip.side
            Layout.minimumWidth: leastWidth
            // In the title bar the strip is as high as the bar: the safe area
            // top margin of the window (the column starts at the window's top).
            implicitHeight: Math.max(implicitBackgroundHeight + topInset + bottomInset, contentHeight + topPadding + bottomPadding, root.titleBarStrip ? column.SafeArea.margins.top : 0)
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

            // A row: the room before the field, the field, the rest, the
            // buttons. Nothing in it lies over another; when the window is
            // too narrow for all, what does not fit goes out at the right end
            // (the buttons, #692), and the field is never over them.
            RowLayout {
                id: strip

                // The width the buttons take, with the gap before them; none
                // when they are not shown.
                readonly property real side: buttons.visible ? buttons.implicitWidth + 8 : 0
                // The field is never narrower than this: its text and its
                // sign stay readable at the least width of the window.
                readonly property real narrowest: 144
                // As wide as it likes (its implicit width) when the window has
                // the room for it in the middle; as the room shrinks, so does
                // it, evenly, to `narrowest` and no further.
                readonly property real fieldWidth: Math.max(narrowest, Math.min(field.implicitWidth, width - 2 * Math.max(side, leftRoom)))
                // The traffic lights at the left (macOS title bar), from the
                // edge of the window; the strip starts ringRoom inside it.
                readonly property real leftRoom: Math.max(0, root.trafficLightsRoom - root.ringRoom)
                // The field is in the middle of the strip while it fits there
                // beside the buttons; then it sits against the buttons, in the
                // room they leave. One formula for both: they are the same
                // place where the field just fits, so it does not jump.
                readonly property real before: Math.max(leftRoom, Math.min(Math.round((width - fieldWidth) / 2), width - side - fieldWidth))

                anchors.fill: parent
                spacing: 0

                Item {
                    Layout.preferredWidth: strip.before
                    Layout.fillWidth: false
                }

                CommandCenter {
                    id: field

                    Layout.preferredWidth: strip.fieldWidth
                    Layout.alignment: Qt.AlignVCenter
                    sessions: layoutView.listForSearch() !== null
                    key: {
                        menuModel.revision;
                        return menuModel.keyOf("shell.palette");
                    }
                    onClicked: root.openSessionSearch()
                }

                Item {
                    Layout.fillWidth: true
                }

                // The tooltip of each button is the key of its command in the
                // table, if it has one on this platform.
                RowLayout {
                    id: buttons

                    objectName: "toolButtons"
                    Layout.alignment: Qt.AlignVCenter
                    visible: root.toolButtons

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
                anchors.margins: Roost.theme.space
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
                            return "Connecting to roostd…";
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
                    // As the Restart button: a click leaves the keyboard in
                    // the panel.
                    focusPolicy: Qt.TabFocus
                    visible: root.connection === "refused" || root.startGivenUp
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

            // The text has the width of the strip to itself, the buttons are
            // under it (as on the Updates page): next to them it got no width
            // at the least width of the window.
            ColumnLayout {
                id: updateRow

                anchors.fill: parent
                anchors.margins: Roost.theme.spaceSmall
                spacing: Roost.theme.spaceSmall

                UpdateStatus {
                    objectName: "updateText"

                    Layout.fillWidth: true
                }

                // Wraps when the buttons do not fit one line; its least width
                // is the widest button, so none is cut.
                Flow {
                    Layout.fillWidth: true
                    Layout.minimumWidth: Math.max(installButton.implicitWidth, linkButton.implicitWidth, dismissButton.implicitWidth)
                    Layout.preferredWidth: 0
                    spacing: Roost.theme.space

                    FormButton {
                        id: installButton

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
                        id: linkButton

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
                        id: dismissButton

                        objectName: "updateDismissButton"
                        flat: true
                        enabled: !Roost.updates.installBusy
                        text: "Dismiss"
                        onClicked: Roost.updates.dismiss()
                    }
                }
            }
        }

        LayoutView {
            id: layoutView

            objectName: "layoutView"
            // No margin: the cards reach the edges of the window, the ring lies inside the card.
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.verticalStretchFactor: 1
            Layout.minimumWidth: layoutView.minimumWidth
            Layout.minimumHeight: layoutView.minimumHeight + shellArea.reserve
            tree: root.layoutTree
            listTypes: root.listPanelTypes
            companionTypes: root.companionPanelTypes
            chatAgents: root.chatAgents
            bottomArea: bottomPanelArea
            shellArea: shellArea
            bottomReserve: shellArea.reserve
            onSlotCreated: slot => root.slotCreated(slot)
            onSessionSearchRequested: root.openSessionSearch()
            onSplitResized: (path, sizes) => root.splitResized(path, sizes)
            onTabChosen: (path, index) => root.tabChosen(path, index)
            panelTypes: root.panelTypes
            panelTypeTitles: root.panelTypeTitles
            panelsWithInputs: root.panelsWithInputs
            experimentalPanelTypes: root.experimentalPanelTypes
            canUndo: root.canUndo
            onLayoutEdit: (action, args) => root.layoutEdit(action, args)

            // Under the work area: the lists at the left edge keep their
            // height, the rest of the layout ends above it.
            ShellArea {
                id: shellArea

                objectName: "shellArea"
                toggleKey: {
                    menuModel.revision;
                    return menuModel.keyOf("terminal.toggleShell");
                }
                anchors.leftMargin: layoutView.workLeft
                anchors.rightMargin: layoutView.workRight
                command: root.shellCommand
                startDirectory: () => root.shellDirectory()
                // The keyboard was in the area: the layout takes it back.
                onHidden: Qt.callLater(root.leaveShell)
                onOpenChanged: if (open) {
                    root.registerShellClipboard();
                }
            }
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

                objectName: "problemsList"
                anchors.fill: parent
                anchors.margins: Roost.theme.spaceSmall
                clip: true
                ScrollBar.vertical: ScrollBar {}
                model: root.shownProblems
                delegate: Label {
                    required property string modelData

                    // The always-on bar lies over the list: the text stops before it.
                    width: ListView.view.width - (ListView.view.contentHeight > ListView.view.height ? ListView.view.ScrollBar.vertical.width : 0)
                    // The text comes from plugins and roostd: as written, not as HTML.
                    textFormat: Text.PlainText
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
            shellKey: {
                menuModel.revision;
                return menuModel.keyOf("terminal.toggleShell");
            }
            items: root.statusItems
            shellOpen: shellArea.open
            shellRunning: shellArea.running
            shellUnseen: shellArea.unseen
            onShellToggled: shellArea.toggle()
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
            Roost.commands.registerCommand("shell.reloadPlugins", () => Roost.call("plugins.reload"));
            Roost.commands.registerCommand("shell.restartDaemon", () => paletteRestartDialog.ask(null));
            Roost.commands.registerCommand("terminal.toggleShell", () => root.toggleShell());
            Roost.commands.registerCommand("terminal.fontBigger", () => root.changeFontSize(1));
            Roost.commands.registerCommand("terminal.fontSmaller", () => root.changeFontSize(-1));
            Roost.commands.registerCommand("terminal.fontDefault", () => root.resetFontSize());
        }
        Qt.callLater(root.measureTitleBar);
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

        lists: layoutView
        anchorField: field
        hiddenCommands: root.hiddenCommands
    }

    RestartDialog {
        id: restartDialog

        // The banner of a refused connection.
        needed: root.connection === "refused" && root.restartOffered
        onRestartConfirmed: root.restartRequested()
        onKeyboardLost: Qt.callLater(layoutView.returnKeyboard)
    }

    // The palette command: its own question, so that the banner's one keeps
    // closing itself when the connection comes back. Like the button of the
    // Plugins page, not while the list of disabled plugins is being written.
    RestartDialog {
        id: paletteRestartDialog

        objectName: "paletteRestartDialog"
        needed: root.daemonRestartable && !root.daemonRestarting && settingsWindow.pendingDisabled === null
        onRestartConfirmed: root.restartRequested()
        onKeyboardLost: Qt.callLater(layoutView.returnKeyboard)
    }

    SettingsWindow {
        id: settingsWindow

        restartable: root.daemonRestartable
        hiddenCommands: root.hiddenCommands
        restarting: root.daemonRestarting
        restartFailure: root.daemonFailure
        onRestartRequested: root.restartRequested()
    }

    AboutWindow {
        id: aboutWindow
    }
}
