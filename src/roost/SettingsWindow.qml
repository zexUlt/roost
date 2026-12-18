import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Roost.Api

// The settings window (design.md §5): two panes. The list of the categories is
// on the left: Appearance, Keys, Updates, Plugins, then one for each plugin that
// has a settings page, by title. The page of the chosen one is on the right, with a
// scroll of its own. One top-level window, made once by Main.qml and shown
// again by open(); closing it only hides it.
//
// Appearance, Updates and Plugins are the document `settings` of the store; every edit
// is one `store.patch` of the one key that was edited, so that the edits of
// other windows and of other keys stay. A plugin's page (`contributes.settings`)
// is an Item that roost::SettingsPages makes with the loader and writes to
// `settingsPages`; it keeps its values in the document of its plugin under the
// key `settings`, and the window shows it only while its category is chosen.
//
// The keys are edited by asking roostd, which writes keymap.json (design.md
// §16, "Запись из окна"): one `keymap.setCommand` carries the whole set of the
// keys of a command, one `keymap.resetCommand` takes the user's keys of it
// back. The window never writes the file itself; the button hands it to the
// system.
ApplicationWindow {
    id: root

    // Read by KeyMatcher: the Shortcut of this window (Cmd+W) is tried before
    // the table, so the matcher does not take the shortcut override of a key
    // here.
    readonly property bool shortcutsFirst: true

    // The themes the window knows.
    property var themeIds: ["default"]
    // Written by C++: [{pluginId, page}], the page being the live Item.
    property var settingsPages: []
    // Written by C++: the user's keymap.json.
    property url keymapFile
    // Whether the button opens the file with the system. A test turns it off;
    // keymapFileRequested follows either way.
    property bool opensFiles: true
    // Whether "Release page" opens the browser. A test turns it off;
    // releaseOpened follows either way.
    property bool opensUrls: true
    // The document `settings` as last seen, and the keys of the table.
    property var settingsDocument: ({})
    // The document has been read (or heard) once: until then `settingsDocument`
    // is the empty default, not what is stored, and the Plugins page neither
    // shows rows nor writes (a switch would replace the stored ids with its
    // own, the note would compare the running set with nothing).
    property bool documentKnown: false
    // `plugins.disabled` as the user wants it, while the document does not say
    // it yet: a click is built on it, not on the document (older), or it would
    // replace the one before. Only one write of it is in flight; clicks in the
    // meantime only change this, and the answer sends it if it differs from
    // what was sent. Null when there is none; dropped at an answer (except one
    // that says the connection went: it stays for `resendDisabled`) and when
    // the read of the document shows it stored.
    property var pendingDisabled: null
    // Ids of commands that the Keys page does not list.
    property var hiddenCommands: []
    // A write of `plugins.disabled` that roostd has not answered.
    property bool disabledWriteOpen: false
    property var keymap: []
    // The plugins as `plugins.list` says them: the commands and the keys that
    // they contribute.
    property var plugins: []
    // The ids that roostd skipped at its start because `plugins.disabled` named
    // them, as `plugins.list` says (installed plugins only).
    property var pluginsSkipped: []
    // The names of those plugins, {id: name}, as `plugins.list` says.
    property var pluginsSkippedNames: ({})
    // The ids of those whose manifest says `experimental: true`.
    property var pluginsSkippedExperimental: []
    // The plugins that the window is not left to be without: the titles and
    // the keys of the window's own commands (the command palette, Cmd+, , the
    // layout, copy and paste) are the `shell` plugin's manifest, and a window
    // with no keys and no palette is a trap. The menu and the button of the
    // settings do not depend on it. The list and the terminal of the layout are
    // plugins that can be replaced (design.md §5), and are not on
    // this list.
    readonly property var requiredPlugins: [shellPluginId]
    readonly property string shellPluginId: "shell"
    // The categories of the Keys page that hold the commands of the `shell`
    // plugin, by the namespace of the id, in order; what has none of the
    // prefixes is in the first.
    readonly property var shellCategories: [
        {
            "title": "Window",
            "prefix": "shell."
        },
        {
            "title": "Layout",
            "prefix": "layout."
        },
        {
            "title": "Terminal",
            "prefix": "terminal."
        }
    ]
    // The last failed write; empty when none.
    property string error
    // Why the document or the table could not be read; empty when they were.
    property string readError
    // The last failed write of the keys; empty when none.
    property string keysError
    // A write of the keys that the window made is under way: from the call
    // until the table that follows it has arrived (the first one after the
    // answer; roostd writes the file, and its watcher publishes the table 100 ms
    // after), or the call fails, or `keysWriteTimeout` passes. The controls of
    // the keys wait for it (as the form of a new session in the sessions panel waits for the
    // start, `newStarting`), so that no second write is made from a table
    // that does not have the first yet. A write that changes nothing is
    // answered with {changed: false} and has no table after it: that answer
    // ends the wait (the timeout is for an answer that never comes).
    property bool keysWriting: false
    // The write was answered without an error, and its table is awaited.
    property bool keysAnswered: false
    // The longest wait for the answer, and then for the table, in ms.
    property int keysWriteTimeout: 3000
    // What to do when the write ends: done(error), error being null.
    property var afterWrite: null
    // Numbers the writes: the answer of one that was given up on is ignored,
    // except that of the last one (see answeredLate).
    property int keysWriteId: 0
    // The write that the wait gave up on without an answer, 0 when none: its
    // answer, if it comes later, tells what the wait could not.
    property int keysTimedOut: 0
    readonly property string noAnswerMessage: "roostd did not answer the change of the keys"
    // Where the keyboard goes when the action on a key is done, null when
    // nowhere: {command, args, when, chords}, the control being the × of the
    // first of `chords` that the row still has, else the "Add key" of the row.
    // The table that follows a write makes the rows anew, and the control that
    // had the keyboard goes with them (it is off during the write besides).
    property var keysFocus: null
    // What the last "Reset" took out, for the line with Undo (design.md §19,
    // "Опасные действия"): {title, params}, the params being the
    // keymap.setCommand that gives the row the keys it had. Null when there
    // is nothing to undo: the next write of the keys, a table that another
    // writer made, or the closing of the window ends it.
    property var keysUndo: null
    // The line with Undo that is shown, to bring it into view.
    property Item keysUndoItem: null
    // The line is new, and is to be brought into view when it is laid out.
    property bool keysUndoReveal: false

    readonly property var terminalFont: settingsDocument.terminalFont ?? ({})
    // The families of the terminal font box. The list of the installed ones is
    // made when the box opens, not before; until then the box has the default
    // entry and the stored family. `familyValues` is the family each text
    // stands for, "" for the default entry.
    property var installedFamilies: []
    property var familyValues: [""]
    // The family the window wrote and the document has not answered yet ("" is
    // the default), undefined when none: one user action writes one patch,
    // although a pick can end in two signals of the box.
    property var pendingFamily: undefined
    // The text the box was last given by the window: leaving the box with it
    // unchanged writes nothing (the document may have changed meanwhile).
    property string shownFamilyText: ""
    readonly property string notInstalledMark: " (not installed)"
    // The window font box: the entries are the default ("" for System),
    // "Same as terminal" (uiFontSameAsTerminal), then the installed families,
    // read when the list opens. `uiFamilyValues` is the value each entry
    // stands for in settings.uiFont.family.
    readonly property string uiFontSameAsTerminal: "@terminal"
    property var uiFamilies: []
    property var uiFamilyValues: [""]
    // The family picked and written, until the document has it, as
    // pendingFamily is for the terminal box.
    property var pendingUiFamily: undefined
    // settings.focusColor {preset, custom}, and the presets in the order of
    // the box.
    readonly property var focusColor: settingsDocument.focusColor ?? ({})
    readonly property var focusPresets: ["base", "contrast", "custom"]
    // The values of settings.macosOptionAsAlt, in the order of the box; a
    // missing or unknown one shows Left Option, as the theme takes it.
    readonly property var optionAsAltModes: ["off", "left", "right", "both"]
    // settings.updates.check as stored; on when the key is not a bool.
    readonly property bool updatesCheck: settingsDocument.updates?.check !== false
    // settings.updates.beta as stored; off unless it is true. The switch is
    // shown where CI publishes a beta package (macOS arm64) only; the key is
    // read everywhere.
    readonly property bool updatesBeta: settingsDocument.updates?.beta === true
    readonly property bool betaBuildsAvailable: Roost.updates?.betaAvailable === true
    // The loaded and the skipped plugins, by name: the rows of the Plugins page.
    // It changes with the plugin list only, not with the document, so that the
    // rows (and the keyboard on one) stay when a switch is written. It is empty
    // until the document is known: a row is made with the state that the
    // document gives.
    readonly property var pluginIds: documentKnown ? buildPluginIds(plugins, pluginsSkipped, pluginsSkippedNames) : []
    // settings.plugins.disabled as roostd reads it: the ids, when it is an
    // array of strings; else nothing is switched off.
    readonly property var storedDisabled: readDisabled(settingsDocument)
    // What the switches, the note and the next click go by: the list that the
    // user wants while it is not the document's yet, else the document's.
    readonly property var effectiveDisabled: pendingDisabled ?? storedDisabled
    // The plugins whose state in the document is not the one that runs: the ids
    // that go off and the ids that come on at the next start of roostd.
    readonly property var turningOff: pluginIds.filter(id => effectiveDisabled.includes(id) && !pluginsSkipped.includes(id))
    readonly property var turningOn: pluginIds.filter(id => !effectiveDisabled.includes(id) && pluginsSkipped.includes(id))
    readonly property string platformName: Qt.platform.os === "osx" ? "mac" : "linux"
    readonly property string otherPlatformName: platformName === "mac" ? "linux" : "mac"
    // The rows of the keys: one for each command and each (args, when) that
    // its keys are for, from the commands of the plugins and the table.
    readonly property var keyRows: buildKeyRows(plugins, keymap)
    // The same rows in groups, one for each category: [{title, rows}].
    // Only the commands that `keysFilter` finds, when it is set.
    readonly property var keyGroups: {
        const groups = [];
        let title = "";
        let group = null;
        for (const row of keyRows) {
            if (row.heading !== "") {
                title = row.heading;
                group = null;
            }
            if (keysFilterWords.length > 0 && !matchesWords(keyRowText(row), keysFilterWords)) {
                continue;
            }
            if (group === null) {
                group = {
                    "title": title,
                    "rows": []
                };
                groups.push(group);
            }
            group.rows.push(row);
        }
        return groups;
    }
    // The width of a combo box and of a short field in a row of a page: the
    // number, or what the font asks when it is more (20 letters and the room
    // of the padding and the arrow; the placeholder of a size field and the
    // padding), so that a large font does not cut what the control shows.
    readonly property real comboWidth: Math.max(280, Math.ceil(20 * formMetrics.averageCharacterWidth) + 24 + Math.round(20 * Roost.theme.fontScale))
    // The least width of a combo box when the window is narrow: the page shown
    // asks no more than the Keys page does, so the least size of the window
    // does not change with the page.
    readonly property real comboLeast: 120
    readonly property real fieldWidth: {
        void formMetrics.font;
        // The longest of the placeholders: the two sizes and the scrollback.
        const longest = Math.max(formMetrics.advanceWidth("default: " + Roost.theme.sizeText(Roost.theme.defaultTerminalFont)), formMetrics.advanceWidth("default: " + Roost.theme.sizeText(Roost.theme.defaultUiFont)), formMetrics.advanceWidth("default: 10000"));
        return Math.max(120, Math.ceil(longest) + 24 + 2 * Roost.theme.cursorRingWidth);
    }
    // The row the capture dialog is for, null when it is closed; and what a
    // key that another command holds waits with until "Move key".
    property var capturing: null
    property var held: null
    // The search (21-ui.md, "Настройки"): what is typed in the field of the
    // list, its words in lower case, and whether there is a query.
    readonly property string searchText: searchField.text
    readonly property var searchWords: searchText.trim() === "" ? [] : searchText.trim().toLowerCase().split(/\s+/)
    readonly property bool searching: searchWords.length > 0
    // The rows of the pages that told the window about themselves
    // (SettingsRow.reportTo), in the order they were made.
    property var searchRows: []
    // The result that Up and Down of the field stopped on; the first one
    // while it is none or is not found any more.
    property Item currentResult: null
    // The Keys page shows only the commands that this finds, when it is set.
    property string keysFilter: ""
    readonly property var keysFilterWords: keysFilter.trim() === "" ? [] : keysFilter.trim().toLowerCase().split(/\s+/)
    // The commands of Keys that the query finds, by name, id and key.
    readonly property var keyMatches: searching ? keyRows.filter(row => matchesWords(keyRowText(row), searchWords)) : []
    // How many results each category has, {key: count}, with a query.
    readonly property var categoryMatches: {
        const counts = {};
        if (searching) {
            for (const category of categories) {
                counts[category.key] = matchCount(category.key);
            }
        }
        return counts;
    }
    readonly property int resultTotal: Object.values(categoryMatches).reduce((sum, count) => sum + count, 0)
    // The result that Enter goes to: a row of a page, or the block of the
    // commands of Keys.
    readonly property Item activeResult: {
        const list = resultList();
        return list.includes(currentResult) ? currentResult : (list.length > 0 ? list[0] : null);
    }

    // The category that the user chose last, kept while the window lives:
    // "appearance", "keys", "updates", "plugins" or "plugin:<id>". The window opens on it.
    property string currentKey: "appearance"
    // The built-in categories, in order.
    readonly property var builtinCategories: [
        {
            "key": "appearance",
            "title": "Appearance",
            "icon": "palette",
            "experimental": false,
            "group": "builtin"
        },
        {
            "key": "keys",
            "title": "Keys",
            "icon": "keyboard",
            "experimental": false,
            "group": "builtin"
        },
        {
            "key": "updates",
            "title": "Updates",
            "icon": "refresh",
            "experimental": false,
            "group": "builtin"
        },
        {
            "key": "plugins",
            "title": "Plugins",
            "icon": "puzzle",
            "experimental": false,
            "group": "builtin"
        }
    ]
    // The icons a category may name (Tabler Icons, THIRD_PARTY_LICENSES): the
    // inside of the 24 by 24 <svg>. A plugin names one with
    // `contributes.settings.icon`; a name that is not here, or none, is puzzle.
    readonly property string defaultCategoryIcon: "puzzle"
    readonly property var categoryIcons: ({
            "palette": '<path d="M12 21a9 9 0 0 1 0 -18c4.97 0 9 3.582 9 8c0 1.06 -.474 2.078 -1.318 2.828c-.844 .75 -1.989 1.172 -3.182 1.172h-2.5a2 2 0 0 0 -1 3.75a1.3 1.3 0 0 1 -1 2.25" /><path d="M7.5 10.5a1 1 0 1 0 2 0a1 1 0 1 0 -2 0" /><path d="M11.5 7.5a1 1 0 1 0 2 0a1 1 0 1 0 -2 0" /><path d="M15.5 10.5a1 1 0 1 0 2 0a1 1 0 1 0 -2 0" />',
            "keyboard": '<path d="M2 8a2 2 0 0 1 2 -2h16a2 2 0 0 1 2 2v8a2 2 0 0 1 -2 2h-16a2 2 0 0 1 -2 -2l0 -8" /><path d="M6 10l0 .01" /><path d="M10 10l0 .01" /><path d="M14 10l0 .01" /><path d="M18 10l0 .01" /><path d="M6 14l0 .01" /><path d="M18 14l0 .01" /><path d="M10 14l4 .01" />',
            "refresh": '<path d="M20 11a8.1 8.1 0 0 0 -15.5 -2m-.5 -4v4h4" /><path d="M4 13a8.1 8.1 0 0 0 15.5 2m.5 4v-4h-4" />',
            "puzzle": '<path d="M4 7h3a1 1 0 0 0 1 -1v-1a2 2 0 0 1 4 0v1a1 1 0 0 0 1 1h3a1 1 0 0 1 1 1v3a1 1 0 0 0 1 1h1a2 2 0 0 1 0 4h-1a1 1 0 0 0 -1 1v3a1 1 0 0 1 -1 1h-3a1 1 0 0 1 -1 -1v-1a2 2 0 0 0 -4 0v1a1 1 0 0 1 -1 1h-3a1 1 0 0 1 -1 -1v-3a1 1 0 0 1 1 -1h1a2 2 0 0 0 0 -4h-1a1 1 0 0 1 -1 -1v-3a1 1 0 0 1 1 -1" />',
            "message": '<path d="M8 9h8" /><path d="M8 13h6" /><path d="M18 4a3 3 0 0 1 3 3v8a3 3 0 0 1 -3 3h-5l-5 3v-3h-2a3 3 0 0 1 -3 -3v-8a3 3 0 0 1 3 -3h12" />',
            "coffee": '<path d="M3 14c.83 .642 2.077 1.017 3.5 1c1.423 .017 2.67 -.358 3.5 -1c.83 -.642 2.077 -1.017 3.5 -1c1.423 -.017 2.67 .358 3.5 1" /><path d="M8 3a2.4 2.4 0 0 0 -1 2a2.4 2.4 0 0 0 1 2" /><path d="M12 3a2.4 2.4 0 0 0 -1 2a2.4 2.4 0 0 0 1 2" /><path d="M3 10h14v5a6 6 0 0 1 -6 6h-2a6 6 0 0 1 -6 -6v-5" /><path d="M16.746 16.726a3 3 0 1 0 .252 -5.555" />',
            "bell": '<path d="M10 5a2 2 0 1 1 4 0a7 7 0 0 1 4 6v3a4 4 0 0 0 2 3h-16a4 4 0 0 0 2 -3v-3a7 7 0 0 1 4 -6" /><path d="M9 17v1a3 3 0 0 0 6 0v-1" />'
        })
    // What the list shows: the built-in ones, then a category for each plugin
    // that has a page, by title.
    readonly property var categories: buildCategories(settingsPages, plugins)
    // The category in force: the chosen one, Appearance when its page is gone
    // (the plugin was unloaded).
    readonly property string shownKey: categories.some(c => c.key === currentKey) ? currentKey : "appearance"
    readonly property int categoryIndex: categories.findIndex(c => c.key === shownKey)

    // Written by Main.qml from the shell: the window can restart roostd (it has
    // the launcher that restarts it for the banner of a refused connection);
    // that restart is under way, or the new roostd is coming up; why the last
    // start or restart failed, else empty.
    property bool restartable: false
    property bool restarting: false
    property string restartFailure: ""

    // The user pressed "Open keymap.json".
    signal keymapFileRequested(url file)
    // The user pressed "Restart roostd" in the callout of the Plugins page.
    signal restartRequested
    // The user pressed "Release page" of the Updates page.
    signal releaseOpened(url page)

    // Shows the window, or raises the one that is shown. `target` is the
    // args of shell.settings: {category: "appearance"|"keys"|"updates"|"plugins"} or
    // {plugin: "<id>"}; without it the window keeps the category chosen last.
    function open(target) {
        const shown = visible;
        // The pages of the plugins are made by the first show.
        show();
        chooseTarget(target);
        if (shown) {
            raise();
        }
        requestActivate();
    }

    // Chooses the category that `target` names. A target that names nothing
    // that exists leaves the choice as it was, with one warning.
    function chooseTarget(target) {
        if (target === undefined || target === null) {
            return;
        }
        let key = "";
        if (isObject(target) && typeof target.plugin === "string" && target.category === undefined) {
            key = "plugin:" + target.plugin;
        } else if (isObject(target) && typeof target.category === "string" && target.plugin === undefined && builtinCategories.some(c => c.key === target.category)) {
            key = target.category;
        }
        if (!categories.some(c => c.key === key)) {
            console.warn("roost: shell.settings: no such settings category: " + JSON.stringify(target));
            return;
        }
        chooseCategory(key);
    }

    function chooseCategory(key) {
        // The chosen one again, with a query: its page is already the shown
        // one, so only the scroll follows.
        const again = key === shownKey;
        currentKey = key;
        if (again && searching) {
            scrollToPage(key);
        }
    }

    // A SettingsRow tells the window that it is there (and that it is gone).
    function registerRow(row) {
        searchRows = searchRows.concat([row]);
    }

    function unregisterRow(row) {
        searchRows = searchRows.filter(one => one !== row);
    }

    function matchesWords(text, words) {
        const lower = text.toLowerCase();
        return words.every(word => lower.includes(word));
    }

    // What the query is looked for in, for a command of Keys.
    function keyRowText(row) {
        return row.title + "\n" + row.command + "\n" + row.keys.map(key => key.text).join("\n");
    }

    function escapeMarkup(text) {
        return text.replace(/&/g, "&amp;").replace(/</g, "&lt;").replace(/>/g, "&gt;").replace(/"/g, "&quot;");
    }

    // The text as rich text, escaped, with every word of the query that it
    // has on the colour `searchMatch`.
    function markup(text) {
        const lower = text.toLowerCase();
        const marks = new Array(text.length).fill(false);
        // A letter that changes its length in lower case shifts the places:
        // such a text is shown with no marks.
        if (lower.length === text.length) {
            for (const word of searchWords) {
                for (let at = lower.indexOf(word); at >= 0; at = lower.indexOf(word, at + word.length)) {
                    marks.fill(true, at, at + word.length);
                }
            }
        }
        const open = '<span style="background-color:' + String(Roost.theme.searchMatch) + '">';
        let out = "";
        let marked = false;
        for (let at = 0; at < text.length; ++at) {
            if (marks[at] !== marked) {
                out += marked ? "</span>" : open;
                marked = marks[at];
            }
            out += escapeMarkup(text[at]);
        }
        return marked ? out + "</span>" : out;
    }

    // The item of a category's page: the page of the window, or the section
    // of a plugin.
    function pageOf(key) {
        void pluginRepeater.count;
        switch (key) {
        case "appearance":
            return appearancePage;
        case "updates":
            return updatesPage;
        case "plugins":
            return pluginsPage;
        case "keys":
            return keysPage;
        }
        for (let at = 0; at < pluginRepeater.count; ++at) {
            const section = pluginRepeater.itemAt(at);
            if (section && "plugin:" + section.pluginId === key) {
                return section;
            }
        }
        return null;
    }

    // The pages in the order they are on the form.
    function pageKeys() {
        return ["appearance", "updates", "plugins"].concat(settingsPages.map(page => "plugin:" + page.pluginId), ["keys"]);
    }

    function matchCount(key) {
        const page = pageOf(key);
        let count = key === "keys" ? keyMatches.length : 0;
        for (const row of searchRows) {
            if (row.found && isInside(row, page)) {
                ++count;
            }
        }
        return count;
    }

    // With a query, a page is on the form if it has a result; else the
    // chosen one is.
    function pageShown(key) {
        return searching ? (categoryMatches[key] ?? 0) > 0 : shownKey === key;
    }

    // With a query every page is `visible`, a page with no result collapsed:
    // a row asks whether its author shows it (`visible`), and a page hidden by
    // `visible` would answer no for every row, so it could never match again.
    function pageVisible(key) {
        return searching || shownKey === key;
    }

    // The room above a page: the pages of the form are 8 apart, and one that is
    // collapsed (or alone) takes none, which a layout's `spacing` cannot say.
    function pageGap(key) {
        if (!searching || !pageShown(key)) {
            return 0;
        }
        for (const other of pageKeys()) {
            if (other === key) {
                return 0;
            }
            if (pageShown(other)) {
                return 8;
            }
        }
        return 0;
    }

    // The results in the order of the form: the rows found, page after page,
    // and the commands of Keys at the end of their page.
    function resultList() {
        const list = [];
        if (!searching) {
            return list;
        }
        for (const key of pageKeys()) {
            const page = pageOf(key);
            for (const row of searchRows) {
                if (row.found && isInside(row, page)) {
                    list.push(row);
                }
            }
            if (key === "keys" && keyMatches.length > 0) {
                list.push(keysResults);
            }
        }
        return list;
    }

    // Up (-1) or Down (1) of the search field: the next result.
    function stepResult(step) {
        const list = resultList();
        if (list.length === 0) {
            return;
        }
        const next = Math.max(0, Math.min(list.length - 1, Math.max(0, list.indexOf(activeResult)) + step));
        currentResult = list[next];
        revealItem(scroll, currentResult);
    }

    // Enter of the search field: the keyboard goes to the control of the
    // result, to the Keys page for the commands.
    function openResult() {
        const result = activeResult;
        if (result === null) {
            return;
        }
        if (result === keysResults) {
            openKeysFiltered();
            return;
        }
        const control = result.firstControl();
        if (control) {
            control.forceActiveFocus(Qt.TabFocusReason);
        }
    }

    // The Keys page with the commands that the query finds, the query cleared.
    function openKeysFiltered() {
        keysFilter = searchText.trim();
        searchField.text = "";
        chooseCategory("keys");
        Qt.callLater(() => {
            const row = groupRepeater.itemAt(0)?.rowRepeater.itemAt(0);
            (row?.resultControl ?? categoryList).forceActiveFocus(Qt.TabFocusReason);
        });
    }

    // Escape: the query goes; the keyboard stays where it was if that place
    // is still on the form, else it is the list's.
    function clearSearch() {
        searchField.text = "";
        const now = activeFocusItem;
        if (now === null || now === contentItem || !now.visible) {
            categoryList.forceActiveFocus(Qt.TabFocusReason);
        }
    }

    // The key of the search: shows the window and puts the keyboard in the
    // field, with its text selected.
    function focusSearch() {
        if (!visible) {
            open();
        }
        searchField.forceActiveFocus(Qt.ShortcutFocusReason);
        searchField.selectAll();
    }

    // With a query, a click on a category goes to its page, which is on the
    // form with the others.
    function scrollToPage(key) {
        const page = pageOf(key);
        if (page === null || !pageShown(key)) {
            return;
        }
        const flick = scroll.contentItem;
        flick.contentY = Math.max(0, Math.min(page.mapToItem(flick.contentItem, 0, 0).y, flick.contentHeight - flick.height));
    }

    // Told to a reader of the screen: how many results the query has.
    function announceResults() {
        if (!searching) {
            return;
        }
        searchAnnouncer.announce(resultTotal === 0 ? 'No settings match "' + searchText.trim() + '"' : resultTotal + (resultTotal === 1 ? " setting found" : " settings found"));
    }
    onSearchTextChanged: {
        currentResult = null;
        scroll.contentItem.contentY = 0;
        Qt.callLater(announceResults);
    }

    function isInside(item, container) {
        for (let up = item; up !== null && up !== undefined; up = up.parent) {
            if (up === container) {
                return true;
            }
        }
        return false;
    }

    // Up (-1) or Down (1) in the list: the next category, none past the ends.
    function stepCategory(step) {
        const next = categoryIndex + step;
        if (next >= 0 && next < categories.length) {
            chooseCategory(categories[next].key);
        }
    }

    // The title of the page of a plugin: `contributes.settings.title`, the id
    // when the manifest has none (the string form has none).
    function pluginTitle(pluginId) {
        const plugin = plugins.find(p => p.id === pluginId);
        const title = plugin?.contributes?.settings?.title;
        return typeof title === "string" && title !== "" ? title : pluginId;
    }

    // The name of the icon of the page of a plugin: `contributes.settings.icon`
    // when the window has it, else puzzle.
    function pluginIcon(pluginId) {
        const name = plugins.find(p => p.id === pluginId)?.contributes?.settings?.icon;
        return typeof name === "string" && Object.keys(categoryIcons).includes(name) ? name : defaultCategoryIcon;
    }

    function buildCategories(pages, pluginList) {
        const own = pages.map(page => ({
                    "key": "plugin:" + page.pluginId,
                    "title": pluginTitle(page.pluginId),
                    "icon": pluginIcon(page.pluginId),
                    "experimental": pluginExperimental(page.pluginId),
                    "group": "plugin"
                }));
        own.sort((a, b) => a.title.localeCompare(b.title) || a.key.localeCompare(b.key));
        return builtinCategories.concat(own);
    }

    // The name of a plugin as the list shows it: the `name` of its manifest
    // (plugins.list gives the id for a manifest without one), the id when the
    // answer has none (a roostd older than the key).
    function nameIn(id, loaded, skippedNames) {
        const name = loaded.find(p => p.id === id)?.name ?? skippedNames[id];
        return typeof name === "string" && name !== "" ? name : id;
    }

    function pluginName(id) {
        return nameIn(id, plugins, pluginsSkippedNames);
    }

    // The manifest of the plugin says `experimental: true`, loaded or skipped.
    function pluginExperimental(id) {
        return plugins.find(p => p.id === id)?.experimental === true || pluginsSkippedExperimental.includes(id);
    }

    // The ids of the plugins that are loaded or were skipped, sorted by name,
    // then by id.
    function buildPluginIds(loaded, skipped, skippedNames) {
        const ids = loaded.map(p => p.id).filter(id => typeof id === "string");
        for (const id of skipped) {
            if (!ids.includes(id)) {
                ids.push(id);
            }
        }
        const names = {};
        for (const id of ids) {
            names[id] = nameIn(id, loaded, skippedNames);
        }
        // Plain comparison, not localeCompare: the order must not depend on the
        // locale of the machine.
        const less = (a, b) => (a < b ? -1 : a > b ? 1 : 0);
        return ids.sort((a, b) => less(names[a].toLowerCase(), names[b].toLowerCase()) || less(names[a], names[b]) || less(a, b));
    }

    // The ids of settings.plugins.disabled, as roostd reads them: [] when the
    // value is not an array of strings (it then switches nothing off).
    function readDisabled(document) {
        const stored = document.plugins?.disabled;
        return Array.isArray(stored) && stored.every(id => typeof id === "string") ? stored : [];
    }

    // The plugin is on in the document.
    function pluginOn(id) {
        return !effectiveDisabled.includes(id);
    }

    // Switches a plugin on or off in the document: one `store.patch` of
    // `plugins.disabled`, the whole array (a merge patch replaces an array).
    // The other ids stay, in their order, those of plugins that are not
    // installed too; an id is in it once. The last id that goes takes the key
    // with it, and the last key of `plugins` takes the object.
    function setPluginOn(id, on) {
        if (!documentKnown || (!on && requiredPlugins.includes(id))) {
            return;
        }
        const held = effectiveDisabled;
        const ids = held.filter((one, at) => one !== id && held.indexOf(one) === at);
        if (!on) {
            ids.push(id);
        }
        pendingDisabled = ids;
        if (!disabledWriteOpen) {
            writeDisabled();
        }
    }

    // The document is read: a click that the old connection did not store
    // (`pendingDisabled` differs from it, and no success answer of its write
    // came) is written again; the list is the whole state wanted, so a write
    // twice is the same write.
    function resendDisabled() {
        if (pendingDisabled === null || disabledWriteOpen) {
            return;
        }
        if (sameArgs(pendingDisabled, storedDisabled)) {
            pendingDisabled = null;
            // The write was stored before the connection went: the error that
            // its lost answer left (if it came in time to set one) is not true.
            error = "";
        } else {
            writeDisabled();
        }
    }

    // Sends `pendingDisabled`: the one write of it in flight.
    function writeDisabled() {
        const ids = pendingDisabled;
        const stored = settingsDocument.plugins;
        const others = (typeof stored === "object" && stored !== null && !Array.isArray(stored)) ? Object.keys(stored).filter(k => k !== "disabled") : [];
        disabledWriteOpen = true;
        const generation = readGeneration;
        patchSettings({
            "plugins": (ids.length === 0 && others.length === 0) ? null : {
                "disabled": ids.length === 0 ? null : ids
            }
        }, err => {
            // An answer of a connection that went. It can come after the read
            // of the loss (it goes through more hops of the GUI queue than
            // `Disconnected`): a success says the list is stored, so the
            // click is not sent again over what changed while roostd was down.
            if (generation !== readGeneration) {
                // A write of the new connection that is open settles the list itself.
                if (!err && !disabledWriteOpen && sameArgs(pendingDisabled, ids)) {
                    pendingDisabled = null;
                }
                return;
            }
            disabledWriteOpen = false;
            // Guard, not an observed case: an error answer before
            // `connectedChanged` (the answer is queued after `Disconnected`, so
            // it has not been reproduced). The click stays for the read at the
            // new connection (`resendDisabled`); `read()` keeps `pendingDisabled`.
            if (err && err.code === -32002) {
                return;
            }
            // The user went on while it was out: that is the one write more.
            // Else the document is the truth: its `store.changed` came before
            // this answer, and after a failure it is what is stored.
            if (pendingDisabled !== null && !sameArgs(pendingDisabled, ids)) {
                writeDisabled();
                return;
            }
            pendingDisabled = null;
        });
    }

    // The names of the plugins as one phrase: "A", "A and B", "A, B and C".
    function nameList(ids) {
        const names = ids.map(id => pluginName(id));
        if (names.length < 2) {
            return names.join("");
        }
        return names.slice(0, -1).join(", ") + " and " + names[names.length - 1];
    }

    // What the callout of the Plugins page says about the plugins that wait for
    // a restart of roostd: "Codex turns off when roostd restarts.", "Codex turns
    // off and Gemini turns on when roostd restarts.".
    function pluginChangeText() {
        const parts = [];
        if (turningOff.length > 0) {
            parts.push(nameList(turningOff) + (turningOff.length > 1 ? " turn off" : " turns off"));
        }
        if (turningOn.length > 0) {
            parts.push(nameList(turningOn) + (turningOn.length > 1 ? " turn on" : " turns on"));
        }
        return parts.join(" and ") + " when roostd restarts.";
    }

    // What a row of the Plugins page says under its switch.
    function pluginNote(id) {
        if (requiredPlugins.includes(id) && pluginOn(id)) {
            return "Required: the keys and the command palette of this window come from it.";
        }
        if (turningOff.includes(id)) {
            return "Goes off when roostd restarts.";
        }
        if (turningOn.includes(id)) {
            return "Comes on when roostd restarts.";
        }
        return "";
    }

    // A page opens at its top, whatever the one before was scrolled to. The
    // keyboard that was in a control of the page that goes is given to the
    // list, so that Up and Down still work (a view with no focus item has no
    // keys until Tab).
    onCategoryIndexChanged: categoryList.follow()
    onShownKeyChanged: {
        if (searching) {
            scrollToPage(shownKey);
            return;
        }
        scroll.contentItem.contentY = 0;
        if (isInside(root.activeFocusItem, scroll.contentItem.contentItem)) {
            categoryList.forceActiveFocus(Qt.TabFocusReason);
        }
    }

    function openKeymap() {
        keymapFileRequested(keymapFile);
        if (opensFiles && keymapFile.toString() !== "") {
            Qt.openUrlExternally(keymapFile);
        }
    }

    // Writes one key of the settings document: the patch is what changed.
    function patchSettings(patch, done) {
        if (Roost.store === null) {
            // The write cannot go: an answer is still due to the caller.
            if (done) {
                done({
                    "message": "Not connected to roostd"
                });
            }
            return;
        }
        const generation = readGeneration;
        const answered = err => {
            if (done) {
                done(err);
            }
            // The answer of a connection that went says nothing of the write
            // that may have been stored: it sets and announces no error, but a
            // failure still drops what was picked and shows the document.
            const stale = generation !== readGeneration;
            if (!stale) {
                error = err ? err.message : "";
            }
            if (err) {
                if (!stale) {
                    // Heard at each failure, also one with the words of the
                    // one before.
                    settingsErrorLine.announce(err.message);
                }
                // The write did not happen: the fields show what is stored.
                pendingFamily = undefined;
                pendingUiFamily = undefined;
                showDocument(true);
            }
        };
        // A patch that cannot be sent (false) never calls back: it is
        // answered here, or a chain of writes would wait for it for good.
        if (!Roost.store.patch("settings", patch, answered)) {
            answered({
                "message": "The write was not sent"
            });
        }
    }

    // Writes one key of the terminal font. The last key of it that goes takes
    // the object with it: a merge patch would leave `{}`.
    function patchTerminalFont(key, value) {
        const font = terminalFont;
        const others = (typeof font === "object" && !Array.isArray(font)) ? Object.keys(font).filter(k => k !== key) : [];
        patchSettings({
            "terminalFont": (value === null && others.length === 0) ? null : {
                [key]: value
            }
        });
    }

    // Makes the entries of the terminal font box: the default first, the stored
    // family if the list does not have it (marked when the theme will not take
    // it, so that the box never shows another entry in its place), then the
    // installed families. The box shows the entry of the stored family.
    function showFamily() {
        const stored = pendingFamily !== undefined ? pendingFamily : terminalFont.family;
        // A name of only spaces is no family: the default entry.
        const name = (stored === undefined || stored === null) ? "" : String(stored).trim();
        const texts = ["System monospace (" + Roost.theme.defaultTerminalFont.family + ")"];
        const values = [""];
        if (name !== "" && !installedFamilies.includes(name)) {
            // "monospace" is the system font itself: the theme takes it.
            const taken = name.toLowerCase() === "monospace" || Roost.theme.isMonospaceFamily(name);
            texts.push(taken ? name : name + notInstalledMark);
            values.push(name);
        }
        for (const family of installedFamilies) {
            texts.push(family);
            values.push(family);
        }
        familyValues = values;
        terminalFamilyBox.model = texts;
        terminalFamilyBox.currentIndex = values.indexOf(name);
        // The text too: the index may not change while the text was typed over.
        terminalFamilyBox.editText = terminalFamilyBox.textAt(terminalFamilyBox.currentIndex);
        shownFamilyText = terminalFamilyBox.editText;
    }

    // The list opens: the installed families are read now, the first time since
    // the window was opened (the first read is the slow one, see the docs).
    // What is typed in the box and not written yet stays.
    function openFamilies() {
        const input = terminalFamilyBox.contentItem;
        const typed = terminalFamilyBox.editText;
        const edited = input.activeFocus;
        if (installedFamilies.length === 0) {
            installedFamilies = Roost.theme.monospaceFamilies();
        }
        showFamily();
        if (edited) {
            terminalFamilyBox.editText = typed;
        }
    }

    // Writes the family that was picked or typed: the text of an entry stands
    // for its family, any other text is a name; empty is the default, as an
    // empty field was.
    function commitFamily(text) {
        const typed = text.trim();
        const at = terminalFamilyBox.model.indexOf(typed);
        const family = at >= 0 ? familyValues[at] : typed;
        const value = family === "" ? null : family;
        if (family !== (pendingFamily ?? (terminalFont.family ?? ""))) {
            pendingFamily = family;
            patchTerminalFont("family", value);
        }
        // The text becomes the entry of what is written (a name that is not
        // installed gets its mark). An open list does it when it closes.
        if (!terminalFamilyBox.popup.visible) {
            showFamily();
        }
    }

    // Escape in the text: back to the shown value, nothing is written.
    function revertFamily() {
        showFamily();
    }

    // The family stored in settings.uiFont, "" when there is none or it is
    // not a name.
    function storedUiFamily() {
        const family = isObject(settingsDocument.uiFont) ? settingsDocument.uiFont.family : undefined;
        return typeof family === "string" ? family.trim() : "";
    }

    // Makes the entries of the window font box: System, Same as terminal, the
    // stored family if the list does not have it (marked when it is not
    // installed, so that the box never shows another entry in its place), then
    // the installed families.
    function showUiFamily() {
        const name = pendingUiFamily !== undefined ? pendingUiFamily : storedUiFamily();
        const texts = ["System (" + Roost.theme.defaultUiFont.family + ")", "Same as terminal"];
        const values = ["", uiFontSameAsTerminal];
        if (name !== "" && name !== uiFontSameAsTerminal && !uiFamilies.includes(name)) {
            // The mark is by the check the theme takes a family by.
            texts.push(Roost.theme.hasFontFamily(name) ? name : name + notInstalledMark);
            values.push(name);
        }
        for (const family of uiFamilies) {
            texts.push(family);
            values.push(family);
        }
        uiFamilyValues = values;
        uiFamilyBox.model = texts;
        uiFamilyBox.currentIndex = values.indexOf(name);
    }

    // Writes the family that was picked; System removes the key.
    function commitUiFamily(index) {
        const family = uiFamilyValues[index];
        if (family === (pendingUiFamily ?? storedUiFamily())) {
            return;
        }
        // The box shows it until the document answers (a list that closes
        // meanwhile does not snap back to the old entry).
        pendingUiFamily = family;
        patchSettings({
            "uiFont": family === "" ? null : {
                "family": family
            }
        });
    }

    // Writes one key of the focus colour, as patchTerminalFont does.
    function patchFocusColor(key, value) {
        const stored = focusColor;
        const others = (typeof stored === "object" && !Array.isArray(stored)) ? Object.keys(stored).filter(k => k !== key) : [];
        patchSettings({
            "focusColor": (value === null && others.length === 0) ? null : {
                [key]: value
            }
        });
    }

    // A swatch of the ring colour is picked: the colour is the custom one, in
    // the same patch as the preset when that is not Custom yet (as the box
    // does for Custom). The colour that is stored already is not written again;
    // the theme reads it in lower case, so the case does not tell them apart.
    function pickFocusColor(color) {
        if (focusColor.preset === "custom") {
            const stored = focusColor.custom;
            if (typeof stored !== "string" || stored.toLowerCase() !== color.toLowerCase()) {
                patchFocusColor("custom", color);
            }
            return;
        }
        patchSettings({
            "focusColor": {
                "preset": "custom",
                "custom": color
            }
        });
    }

    function isObject(value) {
        return typeof value === "object" && value !== null && !Array.isArray(value);
    }

    // Whether the key is in the document in any form, a wrong one too: there
    // is something to reset.
    function isStored(value) {
        return value !== undefined && value !== null;
    }

    // The fields show the document. What the user is typing in is not
    // replaced, unless `force`.
    function showDocument(force) {
        for (const field of [terminalSizeField, uiSizeField, shellScrollbackField, focusCustomField]) {
            if (force || !field.activeFocus) {
                field.text = field.shown();
            }
        }
        // The document answered what was written, if it did.
        if (pendingFamily !== undefined && String(terminalFont.family ?? "") === pendingFamily) {
            pendingFamily = undefined;
        }
        if (pendingUiFamily !== undefined && storedUiFamily() === pendingUiFamily) {
            pendingUiFamily = undefined;
        }
        // Not under an open list (it would close or shift) or a text in use:
        // the box is made again when the list closes or the text is left.
        if (force || !(terminalFamilyBox.popup.visible || terminalFamilyBox.contentItem.activeFocus)) {
            showFamily();
        }
        if (!uiFamilyBox.popup.visible) {
            showUiFamily();
        }
        // A preset that the box does not know shows Base, as the theme takes
        // it (and says so in its problems), not an empty box.
        focusPresetBox.currentIndex = Math.max(0, focusPresets.indexOf(focusColor.preset ?? "base"));
        const optionAsAlt = optionAsAltModes.indexOf(settingsDocument.macosOptionAsAlt);
        optionAsAltBox.currentIndex = optionAsAlt >= 0 ? optionAsAlt : optionAsAltModes.indexOf("left");
        shellIntegrationSwitch.checked = settingsDocument.shellIntegration === true;
        updatesCheckSwitch.checked = updatesCheck;
        updatesBetaSwitch.checked = updatesBeta;
        for (let at = 0; at < pluginRows.count; ++at) {
            pluginRows.itemAt(at).sync();
        }
        themeBox.currentIndex = themeIds.indexOf(settingsDocument.theme ?? "default");
    }

    // Scrolls the form so that the control with the keyboard is in view, with
    // its ring. Only for a control of the form. A control of a row of the Keys
    // page that has the heading of its category (the first row of it) brings
    // the heading into view too.
    function revealFocused(scrollView) {
        revealItem(scrollView, root.activeFocusItem);
    }

    // The same for any item of the form, the line with Undo for one: it is
    // not the keyboard's, and the keyboard does not follow it.
    function revealItem(scrollView, item) {
        const flick = scrollView.contentItem;
        let inForm = false;
        let heading = null;
        for (let up = item; up !== null && !inForm; up = up.parent) {
            if (heading === null && up.headingLabel !== undefined && up.headingLabel !== null && up.headingLabel.visible) {
                heading = up.headingLabel;
            }
            inForm = up === flick.contentItem;
        }
        if (!inForm) {
            return;
        }
        const controlTop = item.mapToItem(flick.contentItem, 0, 0).y - root.ringSpace;
        const bottom = controlTop + item.height + 2 * root.ringSpace;
        // The heading is above the control; where both do not fit, the
        // control stays in view and the heading is cut.
        const top = heading === null ? controlTop : Math.max(Math.min(controlTop, heading.mapToItem(flick.contentItem, 0, 0).y), bottom - flick.height);
        if (top < flick.contentY) {
            flick.contentY = Math.max(0, top);
        } else if (bottom > flick.contentY + flick.height) {
            flick.contentY = Math.min(bottom - flick.height, flick.contentHeight - flick.height);
        }
    }

    // A Reset took the keyboard to the field of its row: the document that
    // its write makes is shown in the fields as it is, also in the one that has
    // the keyboard (it keeps what it shows otherwise).
    property bool resetShowsNext: false

    function applyDocument(document) {
        settingsDocument = document;
        documentKnown = true;
        resendDisabled();
        const force = resetShowsNext;
        resetShowsNext = false;
        showDocument(force);
    }

    function applyKeymap(bindings) {
        keymap = bindings ?? [];
        // A table that the window's own write did not make: the keys may have
        // changed under the line, and Undo would write over the change.
        if (!keysWriting) {
            keysUndo = null;
        }
        // The table that follows the write: the first after its answer.
        if (keysWriting && keysAnswered) {
            endWrite(null);
        }
    }

    function sameArgs(a, b) {
        return JSON.stringify(a ?? null) === JSON.stringify(b ?? null);
    }

    // The row is the one that the line with Undo is for.
    function isUndoRow(row) {
        const params = keysUndo?.params;
        return params !== undefined && row.command === params.command && (row.when ?? "") === (params.when ?? "") && sameArgs(row.args, params.args);
    }

    // The key that a plugin's keybinding gives on a platform, "" for none.
    function contributedKey(binding, platform) {
        if (platform === "mac") {
            if (typeof binding.mac === "string") {
                return binding.mac;
            }
            if (binding.mac === null) {
                return "";
            }
        }
        return typeof binding.key === "string" ? binding.key : "";
    }

    // The title of a command, its id when no plugin declares it.
    function titleOf(command) {
        for (const plugin of plugins) {
            for (const item of plugin.contributes?.commands ?? []) {
                if (item.id === command) {
                    return item.title ?? command;
                }
            }
        }
        return command;
    }

    // One row for each command of the plugins (in their order) and for each
    // (args, when) that it has keys for: those of the table, and where the
    // plugins give it a key. A command with no key has one row, to give it
    // one. A key that the plugins give the row and the table does not have is
    // either one that the user took off (a record of the file that Reset
    // takes out), or one that another entry holds (`held`: Reset of this row
    // does not touch that entry, so it does not help). `shadowed`: a key of a
    // row for any panel that a key of a panel type has too, and where. `changed`: the user has
    // a key of the row in the file, or took a key of its plugins off.
    //
    // The rows are in categories, by the plugin that has the command in
    // `pluginList` (roostd gave each command to one), not by its id: a plugin
    // picks its ids freely. The `shell` plugin's commands go by the namespace
    // of the id (shellCategories), the commands of another plugin to one
    // category with its name. Categories with the same title are one (a
    // plugin named "Terminal" does not make a second heading): the category
    // is where its title first appears, the rows of the shell first, then
    // those of each plugin in their order. The shell's categories come first,
    // the plugins' follow in their order. `heading`: the title of the
    // category on its first row, empty on the others.
    function buildKeyRows(pluginList, bindings) {
        // No prototype: a plugin picks ids and names, and "constructor" or
        // "toString" must not be found by `in` as a key that is not there.
        const commands = Object.create(null);
        const order = [];
        const categories = Object.create(null);
        const categoryOrder = [];
        const categoryFor = title => {
            if (!(title in categories)) {
                categories[title] = {
                    "title": title,
                    "shellRows": [],
                    "rows": []
                };
                categoryOrder.push(title);
            }
            return categories[title];
        };
        for (const shellCategory of shellCategories) {
            categoryFor(shellCategory.title);
        }
        for (const plugin of pluginList) {
            for (const item of plugin.contributes?.commands ?? []) {
                if (typeof item.id === "string" && item.internal !== true && !(item.id in commands) && !hiddenCommands.includes(item.id)) {
                    let rows = null;
                    if (plugin.id === shellPluginId) {
                        const own = shellCategories.find(c => item.id.startsWith(c.prefix));
                        rows = categoryFor((own ?? shellCategories[0]).title).shellRows;
                    } else {
                        // roostd fills `name` (the id when the manifest has
                        // none); the id here is only a guard.
                        rows = categoryFor(typeof plugin.name === "string" && plugin.name !== "" ? plugin.name : plugin.id).rows;
                    }
                    commands[item.id] = {
                        "title": item.title ?? item.id,
                        "rows": rows,
                        "groups": Object.create(null),
                        "names": []
                    };
                    order.push(item.id);
                }
            }
        }
        const groupOf = (command, args, when) => {
            const name = JSON.stringify([args ?? null, when ?? ""]);
            if (!(name in command.groups)) {
                command.groups[name] = {
                    "args": args,
                    "when": when ?? "",
                    "keys": [],
                    "contributed": []
                };
                command.names.push(name);
            }
            return command.groups[name];
        };
        // The pairs (key, `when`) that an earlier contribution took: the first
        // plugin that binds a pair keeps it, as in the registry of roostd
        // (`Keys_`), and a later one, of another plugin or of the same, is
        // ignored there. Its key is the first one's, so the user cannot take
        // it off this command: it is `losing` and never makes the row changed.
        const taken = new Set();
        for (const plugin of pluginList) {
            for (const binding of plugin.contributes?.keybindings ?? []) {
                // roostd's rule, not this window's: a key that it does not
                // bind (an error in either field, only the other platform's
                // field, a bare key with no `when`) is not one the user took
                // off. The chord is in the form that `Keys_` is keyed by.
                const chord = keyChords.actingChord(binding.key, binding.mac, binding.when ?? "");
                if (chord === "") {
                    continue;
                }
                const text = contributedKey(binding, platformName);
                const pair = JSON.stringify([chord, binding.when ?? ""]);
                const losing = taken.has(pair);
                taken.add(pair);
                if (binding.command in commands) {
                    groupOf(commands[binding.command], undefined, binding.when).contributed.push({
                        "text": text,
                        "losing": losing
                    });
                }
            }
        }
        for (const binding of bindings) {
            if (binding.command in commands) {
                groupOf(commands[binding.command], binding.args, binding.when).keys.push({
                    "text": binding.key,
                    "source": binding.source
                });
            }
        }
        for (const id of order) {
            const command = commands[id];
            if (command.names.length === 0) {
                groupOf(command, undefined, "");
            }
            for (const name of command.names) {
                const group = command.groups[name];
                const present = group.keys.map(k => keyChords.sameKey(k.text));
                let takenOff = false;
                const held = [];
                for (const one of group.contributed) {
                    const text = one.text;
                    if (present.includes(keyChords.sameKey(text))) {
                        continue;
                    }
                    const holder = bindings.find(b => keyChords.sameKey(b.key) === keyChords.sameKey(text) && (b.when ?? "") === group.when);
                    if (holder === undefined) {
                        // A losing key held by no one: the user took it off
                        // the first one, not off this row.
                        takenOff = takenOff || !one.losing;
                    } else {
                        held.push({
                            "key": text,
                            "command": holder.command
                        });
                    }
                }
                // A key of a row for any panel that a key of a panel type has
                // too does not work in that panel: the lookup tries the pair
                // with `when` first.
                const shadowed = [];
                if (group.when === "") {
                    for (const key of group.keys) {
                        for (const panelKey of bindings) {
                            if ((panelKey.when ?? "") !== "" && panelKey.command !== id && keyChords.sameKey(panelKey.key) === keyChords.sameKey(key.text)) {
                                shadowed.push({
                                    "key": key.text,
                                    "when": panelKey.when,
                                    "command": panelKey.command
                                });
                            }
                        }
                    }
                }
                command.rows.push({
                    "command": id,
                    "title": command.title,
                    "args": group.args,
                    "when": group.when,
                    "keys": group.keys,
                    "held": held,
                    "shadowed": shadowed,
                    "changed": group.keys.some(k => k.source === "user") || takenOff,
                    "heading": ""
                });
            }
        }
        const rows = [];
        for (const title of categoryOrder) {
            const category = categories[title];
            const own = category.shellRows.concat(category.rows);
            if (own.length > 0) {
                own[0].heading = category.title;
                rows.push(...own);
            }
        }
        return rows;
    }

    // The keys that a table has for one command with these args and `when`.
    function bindingsIn(bindings, command, args, when) {
        return bindings.filter(b => b.command === command && sameArgs(b.args, args) && (b.when ?? "") === (when ?? ""));
    }

    function keysIn(bindings, command, args, when) {
        return bindingsIn(bindings, command, args, when).map(b => b.key);
    }

    // The `repeat` that an entry of keymap.setCommand carries for a key, from
    // the bindings of one platform: what the file has for a binding of the
    // user (`null` when its entry has no field), nothing for a binding of a
    // plugin, which the plugin gives again. A key that a plugin and the user
    // both have (the spellings Ctrl++ and Ctrl+Shift+= are one key) is the
    // user's: the binding of the user is the one that is looked at.
    function repeatOfKey(bindings, key) {
        const found = bindings.find(b => b.source === "user" && keyChords.sameKey(b.key) === keyChords.sameKey(key));
        if (found === undefined) {
            return undefined;
        }
        return found.repeat ?? null;
    }

    // The entries of keymap.setCommand for the keys of a command on this
    // platform (`own`) and on the other (`other`), as the file has them
    // (design.md §16): a key that both platforms have is one entry with `key`
    // (two entries, one for each platform, when their `repeat` differs);
    // one of this platform alone is `mac` on macOS and `key` with `"mac": null`
    // on Linux, so that it applies here only; one of the other platform alone
    // is kept the same way for it.
    //
    // `repeats` is the bindings of the keys, `{own, other}`, when the entries
    // are to carry the `repeat` of the file as it was (the Undo of a reset);
    // else the entries have none and keymap.setCommand gives it by its rules.
    function entriesOf(own, other, repeats) {
        const entries = [];
        const rest = other.slice();
        const push = (entry, repeat) => {
            if (repeat !== undefined) {
                entry.repeat = repeat;
            }
            entries.push(entry);
        };
        for (const key of own) {
            const repeat = repeats ? repeatOfKey(repeats.own, key) : undefined;
            const at = rest.findIndex(k => keyChords.sameKey(k) === keyChords.sameKey(key));
            if (at >= 0) {
                const otherKey = rest.splice(at, 1)[0];
                const otherRepeat = repeats ? repeatOfKey(repeats.other, otherKey) : undefined;
                if (repeat === otherRepeat) {
                    push({
                        "key": key
                    }, repeat);
                } else {
                    // The platforms have the key with a different `repeat`:
                    // one entry cannot say both, so each platform has its own.
                    push(platformName === "mac" ? {
                        "mac": key
                    } : {
                        "key": key,
                        "mac": null
                    }, repeat);
                    push(platformName === "mac" ? {
                        "key": otherKey,
                        "mac": null
                    } : {
                        "mac": otherKey
                    }, otherRepeat);
                }
            } else if (platformName === "mac") {
                push({
                    "mac": key
                }, repeat);
            } else {
                push({
                    "key": key,
                    "mac": null
                }, repeat);
            }
        }
        for (const key of rest) {
            const repeat = repeats ? repeatOfKey(repeats.other, key) : undefined;
            push(platformName === "mac" ? {
                "key": key,
                "mac": null
            } : {
                "mac": key
            }, repeat);
        }
        return entries;
    }

    // The params that name the keys of a command in keymap.setCommand and
    // keymap.resetCommand.
    function targetOf(command, args, when) {
        const params = {
            "command": command
        };
        if (args !== undefined && args !== null) {
            params.args = args;
        }
        if (when !== "") {
            params.when = when;
        }
        return params;
    }

    // The refusal for a caller that is a plugin's code: the helpers of the
    // window that write keys are the window's own. A plugin sets the keys of
    // the commands it declares with Roost.call (which is judged by the
    // dispatcher). Null for the window's own code.
    function pluginRefusal() {
        const plugin = Roost.callerPlugin();
        if (plugin === "") {
            return null;
        }
        return {
            "message": "The keys are set by the settings window itself; plugin " + plugin + " sets the keys of its own commands with Roost.call(\"keymap.setCommand\")"
        };
    }

    function messageOf(err) {
        return err.message ?? String(err);
    }

    function showWrite(err) {
        keysError = err ? messageOf(err) : "";
    }

    // The write of the keys ends: with `error` or, when its table has arrived
    // (or the wait has run out), without. What was waiting for it goes on.
    function endWrite(err) {
        keysWriteTimer.stop();
        keysWriting = false;
        keysAnswered = false;
        const next = afterWrite;
        afterWrite = null;
        if (next) {
            next(err);
        }
        // Not while another write has begun (the second of a "Move key"), nor
        // while the dialog is open: it gives the keyboard back when it closes.
        if (!keysWriting && !captureDialog.visible) {
            restoreKeysFocus();
        }
    }

    // The keyboard goes back to where the user was, after the rows were made
    // anew: see keysFocus. Not taken from a control that the user went to
    // meanwhile.
    function restoreKeysFocus() {
        const target = keysFocus;
        keysFocus = null;
        if (target === null) {
            return;
        }
        const now = activeFocusItem;
        // Lost: on no control (the root item of the scene has no parent), on
        // one of the keys, or on the Undo button that the write took away.
        const lost = now === null || now.parent === null || now === contentItem || now === scroll || ["removeKeyButton", "addKeyButton", "resetKeysButton", "keysUndoButton"].includes(now.objectName);
        if (!lost) {
            return;
        }
        // The row of the target; when it is gone (its last key was taken
        // off), the first row of the command.
        let row = null;
        for (const item of keysPage.entries()) {
            if (item.modelData.command !== target.command) {
                continue;
            }
            if (item.modelData.when === target.when && sameArgs(item.modelData.args, target.args)) {
                row = item;
                break;
            }
            row = row ?? item;
        }
        if (row !== null) {
            row.buttonFor(target.chords).forceActiveFocus(Qt.TabFocusReason);
        }
    }

    // The answer of a write that the wait gave up on: roostd did answer, so
    // what the wait said (it did not) is not the truth. The table that
    // follows is taken as any other.
    function answeredLate(err) {
        if (keysTimedOut !== keysWriteId) {
            return;
        }
        keysTimedOut = 0;
        const said = text => text.endsWith(noAnswerMessage) ? (err ? text.slice(0, text.length - noAnswerMessage.length) + messageOf(err) : "") : text;
        keysError = said(keysError);
        captureDialog.problem = said(captureDialog.problem);
    }

    // One write of the keys, alone: `send(answered)` makes the call (or the
    // calls) and says answered(error) with the answer to the one that writes;
    // done(error) follows when the write has ended, see keysWriting. A second
    // write while one is under way is refused, not queued: the controls are
    // off meanwhile, so it is a caller that does not look at them.
    function writeKeys(send, done) {
        if (keysWriting) {
            done({
                "message": "The previous change of the keys is still being saved"
            });
            return;
        }
        keysUndo = null;
        const id = ++keysWriteId;
        keysWriting = true;
        keysAnswered = false;
        afterWrite = done;
        // No answer is waited for longer than this either: a call that is
        // never answered must not leave the controls off.
        keysTimedOut = 0;
        keysWriteTimer.restart();
        send((err, result) => {
            if (id !== keysWriteId) {
                return;
            }
            if (!keysWriting) {
                answeredLate(err);
                return;
            }
            if (err) {
                endWrite(err);
            } else if (result?.changed === false) {
                // The file stays as it is: no table follows, nothing to wait for.
                endWrite(null);
            } else {
                keysAnswered = true;
                keysWriteTimer.restart();
            }
        });
    }

    // Sets the whole set of the keys of a command in one keymap.setCommand:
    // `change(keys)` makes its keys on this platform from the keys it has
    // when the write is made (the table as it is then, not as it was when
    // the user began: the table may have moved on), those of the other
    // platform are read now and sent as they are, so that the file keeps them.
    // done(error), when the table that follows the write has arrived.
    function setKeys(command, args, when, change, done) {
        const refusal = pluginRefusal();
        if (refusal !== null) {
            done(refusal);
            return;
        }
        writeKeys(answered => {
            Roost.call("keymap.get", {
                "platform": otherPlatformName
            }, (err, result) => {
                if (err) {
                    answered(err);
                    return;
                }
                const params = targetOf(command, args, when);
                params.entries = entriesOf(change(keysIn(keymap, command, args, when)), keysIn(result.bindings ?? [], command, args, when));
                Roost.call("keymap.setCommand", params, answered);
            });
        }, done);
    }

    function withoutKey(keys, text) {
        return keys.filter(k => keyChords.sameKey(k) !== keyChords.sameKey(text));
    }

    function withKey(keys, text) {
        return withoutKey(keys, text).concat([text]);
    }

    // The keyboard is to go to the × of `chords` (the first that is still
    // there), else to "Add key", of the row.
    function keepFocus(row, chords) {
        keysFocus = {
            "command": row.command,
            "args": row.args,
            "when": row.when,
            "chords": chords
        };
    }

    function removeKey(row, text) {
        const keys = row.keys.map(k => k.text);
        keepFocus(row, keys.slice(keys.indexOf(text)));
        setKeys(row.command, row.args, row.when, keys => withoutKey(keys, text), showWrite);
    }

    function resetKeys(row) {
        const refusal = pluginRefusal();
        if (refusal !== null) {
            showWrite(refusal);
            return;
        }
        keepFocus(row, []);
        const target = targetOf(row.command, row.args, row.when);
        // What the row has now, on both platforms, as keymap.setCommand takes
        // it: read with the write, from the table as it is then.
        let undo = null;
        writeKeys(answered => {
            Roost.call("keymap.get", {
                "platform": otherPlatformName
            }, (err, result) => {
                if (err) {
                    answered(err);
                    return;
                }
                const own = bindingsIn(keymap, row.command, row.args, row.when);
                const other = bindingsIn(result.bindings ?? [], row.command, row.args, row.when);
                undo = {
                    "title": row.title,
                    "params": Object.assign({}, target, {
                        "entries": entriesOf(own.map(b => b.key), other.map(b => b.key), {
                            "own": own,
                            "other": other
                        })
                    })
                };
                Roost.call("keymap.resetCommand", target, answered);
            });
        }, err => {
            showWrite(err);
            // A reset that takes nothing out has nothing to give back.
            if (!err && row.changed === true) {
                keysUndo = undo;
                // Once per reset, here and not from the line: the line is made
                // anew with its row, and would say it again.
                scroll.Accessible.announce("Keys of " + undo.title + " reset, Undo is available", Accessible.Polite);
                keysUndoReveal = true;
            }
        });
    }

    // The line with Undo in view: the keyboard stays on a neighbour of the
    // row, and the line, the only way back, may be below the visible part.
    // At the first frame after the line was made, when the layout has put it.
    function revealUndoLine() {
        if (keysUndoReveal && keysUndoItem && keysUndoItem.height > 0) {
            keysUndoReveal = false;
            revealItem(scroll, keysUndoItem);
        }
    }

    // Gives the row the keys that "Reset" took out, in one keymap.setCommand.
    function undoResetKeys() {
        const undo = keysUndo;
        const refusal = pluginRefusal();
        if (undo === null || keysWriting || refusal !== null) {
            return;
        }
        keepFocus({
            "command": undo.params.command,
            "args": undo.params.args,
            "when": undo.params.when ?? ""
        }, []);
        writeKeys(answered => Roost.call("keymap.setCommand", undo.params, answered), showWrite);
    }

    function addKey(row) {
        if (keysWriting) {
            return;
        }
        keepFocus(row, []);
        capturing = row;
        held = null;
        captureDialog.commandTitle = row.title;
        captureDialog.open();
    }

    // The write of a capture has failed: the dialog says why and stays for
    // another key, and the keys section keeps the text after it closes.
    function captureFailed(err, prefix) {
        const text = prefix + messageOf(err);
        keysError = text;
        held = null;
        captureDialog.problem = text;
        captureDialog.conflict = "";
    }

    // Gives the command of the row the chord, from the keys it has now; the
    // dialog closes when the write has ended.
    function addChord(row, chord) {
        setKeys(row.command, row.args, row.when, keys => withKey(keys, chord), err => {
            if (err) {
                captureFailed(err, "");
            } else {
                keysError = "";
                captureDialog.close();
            }
        });
    }

    // A chord was pressed in the dialog. A key that the command has is no
    // news; one that another command holds in the same panel type waits for
    // "Move key"; any other is written. While a write is under way the chord is
    // dropped: the dialog says so.
    function captureChord(chord) {
        const row = capturing;
        if (row === null || keysWriting) {
            return;
        }
        captureDialog.problem = "";
        if (keysIn(keymap, row.command, row.args, row.when).some(k => keyChords.sameKey(k) === keyChords.sameKey(chord))) {
            captureDialog.problem = chord + " is already a key of " + row.title;
            return;
        }
        const holder = keyChords.holder(chord, row.when);
        if (holder.command === undefined) {
            addChord(row, chord);
            return;
        }
        warnOf(chord, holder);
    }

    function warnOf(chord, holder) {
        held = {
            "chord": chord,
            "command": holder.command,
            "args": holder.args
        };
        captureDialog.conflict = chord + " is bound to " + titleOf(holder.command) + "; it will lose this key";
    }

    // The user confirmed: this command gets the key first (the lower entry of
    // the file wins, so the table has the key on it from then on), then the
    // other gives it up: its entry of the key leaves the file, so that it does
    // not stay under the winning one. A key that a plugin gives to the other
    // is not unbound by that (roostd cannot tell it from a key that is only
    // shadowed, and the second call answers {changed: false}): it returns to
    // the other when this one is reset or loses the key. Each set is made from
    // the table as it is at that moment, and the second waits for the table
    // that follows the first (or for the answer {changed: false}: none
    // follows). If the second write fails the table is right all the same, and
    // the dialog says so.
    function confirmHeld() {
        const row = capturing;
        const key = held;
        if (row === null || key === null || keysWriting) {
            return;
        }
        // The command has the key now (the file gave it meanwhile): nothing
        // to take from another.
        if (keysIn(keymap, row.command, row.args, row.when).some(k => keyChords.sameKey(k) === keyChords.sameKey(key.chord))) {
            held = null;
            captureDialog.conflict = "";
            captureDialog.problem = key.chord + " is already a key of " + row.title;
            return;
        }
        // Who holds the key now: a change meanwhile (another window, the
        // file) is warned of anew, not overwritten by the old warning.
        const now = keyChords.holder(key.chord, row.when);
        if (now.command === undefined) {
            addChord(row, key.chord);
            return;
        }
        if (now.command !== key.command || !sameArgs(now.args, key.args)) {
            warnOf(key.chord, now);
            return;
        }
        setKeys(row.command, row.args, row.when, keys => withKey(keys, key.chord), err => {
            if (err) {
                captureFailed(err, "");
                return;
            }
            setKeys(key.command, key.args, row.when, keys => withoutKey(keys, key.chord), err2 => {
                if (err2) {
                    captureFailed(err2, row.title + " has " + key.chord + " now, but " + titleOf(key.command) + " could not give it up: ");
                } else {
                    keysError = "";
                    captureDialog.close();
                }
            });
        });
    }

    // The text of a size field: a number, or empty for the default. A text
    // that is not a number is no edit: undefined.
    function sizeOf(text) {
        const trimmed = text.trim();
        if (trimmed === "") {
            return null;
        }
        const value = Number(trimmed);
        return Number.isFinite(value) ? value : undefined;
    }

    objectName: "settingsWindow"
    title: "Settings"
    // On macOS: a title and a close button, no minimize, zoom or full-screen
    // button (Apple HIG, Settings: "Dim a settings window's minimize and
    // maximize buttons"). With Qt.CustomizeWindowHint and no
    // Qt.WindowFullscreenButtonHint Qt gives the window the collection
    // behaviour FullScreenAuxiliary instead of FullScreenPrimary
    // (QCocoaWindow::setWindowFlags in qtbase), so while the main window is
    // full screen this one opens over it and not as a space of its own. Linux
    // keeps the flags of a plain window.
    flags: Qt.platform.os === "osx" ? (Qt.Window | Qt.CustomizeWindowHint | Qt.WindowTitleHint | Qt.WindowCloseButtonHint) : Qt.Window
    // No less than the least size, or it sets nothing: the least width is the
    // list, the widest page and the margins, as measured in the tests.
    width: 800
    height: 720
    // The window is no smaller than its layout: no category is cut and the
    // page is not lost. The layout adds the margins of the window and of the
    // card, which are anchors and not part of it.
    minimumWidth: content.Layout.minimumWidth + 2 * root.contentMargin
    minimumHeight: content.Layout.minimumHeight + 2 * root.contentMargin
    visible: false
    // A window of its own, not a sheet of the main one.
    transientParent: null
    color: Roost.theme.canvas
    font: Roost.theme.uiFont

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

    // The first show loads the document and the table: a window that is
    // never opened asks the daemon for nothing (a refused connection is
    // retried by a request). A read that fails shows why and is made again
    // at the next connection, which also brings what changed while there was
    // none.
    property bool shownOnce: false
    // A read sent before the connection went is of the old one.
    property int readGeneration: 0

    // A read that failed: the line says it and the reader hears it, the new
    // part only (the line joins this and the error of a write).
    function failRead(message) {
        readError = message;
        settingsErrorLine.announce(message);
    }

    function read() {
        const generation = ++readGeneration;
        // The document held is of the connection that went (or of none yet)
        // until the answer of this read; applyDocument knows it again.
        documentKnown = false;
        // A click of the plugin switches that was not stored is kept: the
        // answer of this read sends it again (`resendDisabled`).
        disabledWriteOpen = false;
        if (!Roost.connected) {
            failRead("Not connected to roostd; the settings are read when it is.");
            return;
        }
        readError = "";
        const failed = err => {
            failRead("Could not read the settings: " + (err.message ?? err));
        };
        if (Roost.store !== null) {
            Roost.store.get("settings", (err, result) => {
                if (generation !== readGeneration) {
                    return;
                }
                if (err) {
                    failed(err);
                } else {
                    applyDocument(result.document);
                }
            });
        }
        Roost.call("keymap.get", undefined, (err, result) => {
            if (generation !== readGeneration) {
                return;
            }
            if (err) {
                failed(err);
            } else {
                applyKeymap(result.bindings);
            }
        });
        readPlugins(generation, failed);
    }

    // The commands and the keys of the plugins; read at each opening too, as
    // the plugins may have changed while the window was closed.
    function readPlugins(generation, failed) {
        Roost.call("plugins.list", undefined, (err, result) => {
            if (generation !== readGeneration) {
                return;
            }
            if (err) {
                failed(err);
            } else {
                plugins = result.plugins ?? [];
                pluginsSkipped = result.disabled ?? [];
                pluginsSkippedNames = result.disabledNames ?? ({});
                pluginsSkippedExperimental = result.disabledExperimental ?? [];
            }
        });
    }

    onVisibleChanged: {
        if (!visible) {
            // The query and the filter of Keys go with the window.
            searchField.text = "";
            keysFilter = "";
            // The list of the installed families is read again at the next
            // opening of the window.
            installedFamilies = [];
            // The window closed: the line with Undo goes.
            keysUndo = null;
        }
        if (!visible) {
            return;
        }
        // The keyboard is in the window, on its list, as it was not left in
        // it by a close (the keys of the window, the search among them, are
        // found by the item that has the keyboard).
        if (!isInside(activeFocusItem, content)) {
            categoryList.forceActiveFocus(Qt.TabFocusReason);
        }
        if (shownOnce) {
            if (Roost.connected) {
                readPlugins(readGeneration, err => {
                    failRead("Could not read the settings: " + (err.message ?? err));
                });
            }
            return;
        }
        shownOnce = true;
        if (Roost.bus !== null) {
            Roost.bus.subscribe("keymap.changed", root, (name, payload) => {
                if (payload.platform === platformName) {
                    applyKeymap(payload.bindings);
                }
            });
        }
        read();
    }

    Connections {
        target: Roost

        function onConnectedChanged() {
            if (root.shownOnce) {
                root.read();
            }
        }

        // A new connection says Connected before roostd has answered the new
        // plugins.list, so the read of the connection gets the old one; the
        // answer comes after it, with this signal. The plugins that roostd
        // skipped are the ones of its last start: the restart note goes here.
        function onPluginsChanged() {
            if (root.shownOnce && Roost.connected) {
                root.readPlugins(root.readGeneration, err => {
                    root.failRead("Could not read the settings: " + (err.message ?? err));
                });
            }
        }
    }

    Connections {
        target: Roost.store

        function onChanged(plugin, document) {
            if (plugin === "settings") {
                root.applyDocument(document);
            }
        }
    }

    // What the ring of a focused control takes outside of it: the gap and the
    // ring (design.md §18). The scroll area leaves it free.
    readonly property int ringSpace: 2 + Roost.theme.cursorRingWidth
    // The room round the block of the commands that the search finds: as a
    // row has it.
    readonly property real resultPadding: 12
    // The height of a row of the list of categories: `controlHeight`, or the
    // line of its name with 8 above and below at a large font.
    readonly property real categoryRowHeight: Math.max(Roost.theme.controlHeight, Math.ceil(categoryMetrics.height) + 16)
    // The padding of a row of the list, at each side of its name.
    readonly property real categoryPadding: 12
    // The icon of a row, the gap after it and the gap before "experimental".
    readonly property real categoryIconSize: 16
    readonly property real categoryGap: 8
    // The height of the heading "Plugin pages".
    readonly property real categorySectionHeight: 30
    // The bottom of the first control of a page, from the top of the scroll
    // area: the title of the page, the head of the group and the first row of
    // it (its text wrapped at the least width of the row), with the padding.
    // The width of a row of the card, whether its page is shown or not.
    readonly property real rowWidth: pages.width - 2 * cardBorder
    function firstControlBottom(title, group, row) {
        return title.Layout.topMargin + title.implicitHeight + title.parent.spacing + group.Layout.topMargin + group.cardTop + 1 + row.leastBottom + row.padding + scroll.topPadding + scroll.bottomPadding;
    }
    // The least height of the page: the first control of each page that has
    // text above it stays in sight, whatever the font wraps to.
    readonly property real pageLeastHeight: Math.max(firstControlBottom(appearanceTitle, fontsGroup, fontRow), Qt.platform.os === "osx" ? firstControlBottom(keysTitle, optionAsAltGroup, optionAsAltRow) : firstControlBottom(keysTitle, keymapGroup, keymapRow))
    // The room between the edge of the window and the card (design.md §18).
    readonly property real cardMargin: Roost.theme.space
    // The room around the list of categories, inside the card: the ring of a
    // row is inside the row, so the list needs no more than a gap to the edge.
    readonly property real listInset: 4
    // The border of the card.
    readonly property real cardBorder: 1
    // The room between the edge of the window and the layout of the card: the
    // margin, and the border of the card.
    readonly property real contentMargin: cardMargin + cardBorder

    component SectionTitle: Label {
        font: Roost.theme.titleFont
        Layout.topMargin: Roost.theme.space
    }

    // What is wrong with one setting of the theme (Roost.theme.settingsProblems),
    // under the row of it (in its `footer`).
    component SettingProblems: Label {
        required property string setting

        Layout.fillWidth: true
        visible: text !== ""
        textFormat: Text.PlainText
        wrapMode: Text.Wrap
        font: Roost.theme.metaFont
        color: Roost.theme.warning
        text: Roost.theme.settingsProblems.filter(p => p.setting === setting).map(p => p.text).join("\n")
    }

    // The font in force under a field whose stored value is not the one in
    // force: shown while the theme has a problem with the key.
    component SettingInUse: Label {
        required property string setting
        required property font inUse

        Layout.fillWidth: true
        wrapMode: Text.Wrap
        font: Roost.theme.metaFont
        color: Roost.theme.textMuted
        visible: Roost.theme.settingsProblems.some(p => p.setting === setting)
        text: "In use: " + inUse.family + " / " + Roost.theme.sizeText(inUse)
    }

    // A row of the built-in pages. The reset button hides when the setting is
    // back at its default; `returnTo` takes the keyboard when the button had
    // it. A field with the keyboard keeps what it shows: show the reset.
    component SettingRow: SettingsRow {
        onFocusReturned: {
            root.resetShowsNext = true;
            Qt.callLater(root.showDocument, true);
        }
    }

    // A square button with a picture of Tabler Icons (THIRD_PARTY_LICENSES)
    // instead of a word, 28 by 28 as the x: a RoostIconButton that keeps the
    // surface and the frame of a FormButton. `paths` is the inside of the
    // icon's 24 by 24 <svg>. The name for the reader of the screen and the tip
    // are the caller's.
    component IconButton: RoostIconButton {
        variant: "normal"
    }

    // The chord of a key press and the holder of a key, from C++.
    KeyChords {
        id: keyChords
    }

    // The longest a write of the keys is waited for: it ends the wait even if
    // the table that follows never comes (a write that changes nothing has
    // none, an event can be lost).
    Timer {
        id: keysWriteTimer

        interval: root.keysWriteTimeout
        onTriggered: {
            if (!root.keysAnswered) {
                root.keysTimedOut = root.keysWriteId;
            }
            root.endWrite(root.keysAnswered ? null : {
                "message": root.noAnswerMessage
            });
        }
    }

    // The question before "Restart roostd" of the Plugins page: this window
    // has its own, the one of Main.qml would open in the main window.
    RestartDialog {
        id: restartDialog

        // The condition that shows and enables the button of the callout.
        needed: root.turningOff.length + root.turningOn.length > 0 && root.restartable && !root.restarting && root.pendingDisabled === null
        onRestartConfirmed: root.restartRequested()
        // The button that asked goes off while roostd restarts: the keyboard
        // is the list of categories', as for a page that goes.
        onKeyboardLost: categoryList.forceActiveFocus(Qt.TabFocusReason)
    }

    // Every close (Escape, Cmd+W, the close button) ends the edit first, so a
    // value that is being typed is written as if Return was pressed: a field
    // writes on editingFinished, which it emits when it loses the focus.
    onClosing: contentItem.forceActiveFocus()

    // The key of the search is a command of the keymap (shell.searchSettings,
    // `when` settings.window, the panel type of `content` below).
    // `Roost.commands` is null in a window that has no API (some tests).
    Component.onCompleted: {
        if (Roost.commands !== null) {
            Roost.commands.registerCommand("shell.searchSettings", () => root.focusSearch());
        }
    }

    // Says a text to the reader of the screen: an attached `Accessible` is of
    // an item, not of the window.
    Item {
        id: searchAnnouncer

        function announce(text) {
            Accessible.announce(text, Accessible.Polite);
        }
    }

    // Cmd+W (Ctrl+W on Linux) closes the window. While the capture dialog is
    // open the key is the answer of the user, as every key there: the modal
    // popup takes it before the shortcut. The shortcut is always enabled (the
    // two of Main.qml are off while the keymap is loaded) and is read before
    // KeyMatcher, so a Cmd+W from keymap.json does not run in this window.
    Shortcut {
        context: Qt.WindowShortcut
        sequences: [StandardKey.Close]
        onActivated: root.close()
    }

    KeyCaptureDialog {
        id: captureDialog

        busy: root.keysWriting
        onCaptured: chord => root.captureChord(chord)
        onConfirmed: root.confirmHeld()
        onClosed: {
            root.capturing = null;
            root.held = null;
            if (!root.keysWriting) {
                root.restoreKeysFocus();
            }
        }
    }

    Rectangle {
        objectName: "settingsCard"
        anchors.fill: parent
        anchors.margins: root.cardMargin
        radius: Roost.theme.radiusCard
        color: Roost.theme.surface
        border.width: root.cardBorder
        border.color: Roost.theme.line
    }

    FontMetrics {
        id: formMetrics

        font: Roost.theme.uiFont
    }

    // The line of the name of a category, in the font of its row.
    FontMetrics {
        id: categoryMetrics

        font: Roost.theme.rowFont
    }

    RowLayout {
        id: content

        // Escape closes the window when the focused control has not used it:
        // an open list of a combo box, the text of the family box (it goes back
        // to the shown value) and the capture dialog take it first, so only an
        // Escape that nobody accepted comes up here. Not a Shortcut: it would
        // take the Escape of the family text before the box.
        Keys.onEscapePressed: {
            if (root.searching) {
                root.clearSearch();
            } else {
                root.close();
            }
        }
        // The place of the keys of the window in the keymap: the key of the
        // search has this `when` (KeyMatcher::PanelTypeOf).
        objectName: "settingsPanel"
        readonly property string panelType: "settings.window"
        anchors.fill: parent
        anchors.margins: root.contentMargin
        spacing: 0

        // The search field and, under it, the categories.
        ColumnLayout {
            Layout.fillHeight: true
            spacing: 0

            RoostField {
                id: searchField

                objectName: "settingsSearch"
                Layout.fillWidth: true
                // The list is as wide as the field: its placeholder is not cut.
                Layout.minimumWidth: Math.ceil(implicitWidth)
                Layout.margins: root.listInset
                Layout.bottomMargin: 0
                label: "Search settings"
                placeholderText: "Search settings"
                // A new query looks through all the commands and groups, not
                // through what "Show N in Keys" left. Not the empty text:
                // openKeysFiltered clears the field after it sets the filter.
                onTextChanged: {
                    if (text !== "") {
                        root.keysFilter = "";
                    }
                }
                Keys.onUpPressed: root.stepResult(-1)
                Keys.onDownPressed: root.stepResult(1)
                Keys.onReturnPressed: root.openResult()
                Keys.onEnterPressed: root.openResult()
                // The first Escape takes the query away; with none, it comes
                // up to the window, which closes.
                Keys.onEscapePressed: event => {
                    event.accepted = root.searching;
                    if (event.accepted) {
                        root.clearSearch();
                    }
                }
            }

            // The categories: Up and Down choose one and the page follows at
            // once; Tab goes on into the page.
            ListView {
                id: categoryList

                objectName: "categoryList"
                // The longest name and the padding of its row; the list shows
                // every category.
                Layout.minimumWidth: {
                    let widest = 0;
                    for (let i = 0; i < categoryMeasure.count; ++i) {
                        widest = Math.max(widest, categoryMeasure.itemAt(i)?.need ?? 0);
                    }
                    return widest + 2 * root.categoryPadding;
                }
                Layout.preferredWidth: 150
                Layout.fillWidth: true
                Layout.minimumHeight: root.categories.length * root.categoryRowHeight + (root.categories.some(c => c.group === "plugin") ? root.categorySectionHeight : 0)
                Layout.margins: root.listInset
                Layout.fillHeight: true
                focus: true
                activeFocusOnTab: true
                clip: true
                interactive: false
                keyNavigationEnabled: false
                boundsBehavior: Flickable.StopAtBounds

                // What a row of the list asks for, without the padding: the icon, the name
                // and for an experimental one the muted word. Measured by a Text of the same
                // font and text as the one in the row (not by the advance of the font, which
                // is not what the layout of the text comes to), so the list is as wide as
                // the names need, by construction.
                Item {
                    visible: false

                    Text {
                        id: experimentalMeasure

                        font: Roost.theme.metaFont
                        text: "experimental"
                    }

                    Repeater {
                        id: categoryMeasure

                        model: root.categories

                        delegate: Text {
                            required property var modelData
                            readonly property real need: root.categoryIconSize + root.categoryGap + Math.ceil(implicitWidth) + (modelData.experimental ? root.categoryGap + Math.ceil(experimentalMeasure.implicitWidth) : 0)

                            font: Roost.theme.rowFont
                            text: modelData.title
                        }
                    }
                }

                model: root.categories
                // The heading of the pages of the plugins, after the built-in ones.
                section.property: "group"
                section.criteria: ViewSection.FullString
                section.delegate: Item {
                    required property string section

                    objectName: "categorySection"
                    width: ListView.view.width
                    height: section === "plugin" ? root.categorySectionHeight : 0
                    visible: section === "plugin"

                    Label {
                        anchors.left: parent.left
                        anchors.leftMargin: root.categoryPadding
                        anchors.bottom: parent.bottom
                        anchors.bottomMargin: Roost.theme.spaceSmall
                        font: Roost.theme.metaFont
                        color: Roost.theme.textMuted
                        visible: section === "plugin"
                        text: "Plugin pages"
                        Accessible.role: Accessible.Heading
                    }
                }
                // The row of the shown category. A view resets its current row to
                // the first one when its model changes, while `categoryIndex`
                // stays, so a binding is not enough: the row is set again at each
                // change of the shown category and of the model.
                function follow() {
                    currentIndex = root.categoryIndex;
                }
                Component.onCompleted: follow()
                onModelChanged: follow()
                onCountChanged: follow()
                Keys.onUpPressed: root.stepCategory(-1)
                Keys.onDownPressed: root.stepCategory(1)
                Accessible.role: Accessible.List
                Accessible.name: "Settings categories"

                delegate: ItemDelegate {
                    id: category

                    required property int index
                    required property var modelData

                    objectName: "categoryItem"
                    width: ListView.view.width
                    implicitHeight: root.categoryRowHeight
                    leftPadding: root.categoryPadding
                    rightPadding: root.categoryPadding
                    focusPolicy: Qt.NoFocus
                    highlighted: ListView.isCurrentItem
                    font: Roost.theme.rowFont
                    text: modelData.title
                    onClicked: root.chooseCategory(modelData.key)
                    Accessible.role: Accessible.ListItem
                    // With a query: how many results the category has.
                    readonly property int matches: root.categoryMatches[modelData.key] ?? 0
                    readonly property bool muted: root.searching && matches === 0
                    Accessible.name: (modelData.experimental ? modelData.title + ", experimental" : modelData.title) + (root.searching ? ", " + (matches === 1 ? "1 result" : matches + " results") : "")
                    Accessible.selectable: true
                    Accessible.selected: ListView.isCurrentItem

                    contentItem: RowLayout {
                        spacing: root.categoryGap

                        Icon {
                            objectName: "categoryIcon"
                            size: root.categoryIconSize
                            color: category.muted ? Roost.theme.textMuted : (category.highlighted ? Roost.theme.text : Roost.theme.textSecondary)
                            paths: root.categoryIcons[category.modelData.icon]
                        }

                        Text {
                            objectName: "categoryTitle"
                            Layout.fillWidth: true
                            text: category.text
                            font: category.font
                            elide: Text.ElideRight
                            verticalAlignment: Text.AlignVCenter
                            color: category.muted ? Roost.theme.textMuted : Roost.theme.text
                        }

                        Text {
                            objectName: "categoryCount"
                            visible: root.searching && category.matches > 0
                            text: category.matches
                            font: Roost.theme.metaFont
                            verticalAlignment: Text.AlignVCenter
                            color: Roost.theme.accent
                        }

                        // The mark of a plugin that is not finished: muted, at the
                        // right edge, not glued to the name.
                        Text {
                            objectName: "categoryExperimental"
                            visible: category.modelData.experimental
                            text: "experimental"
                            font: Roost.theme.metaFont
                            verticalAlignment: Text.AlignVCenter
                            color: Roost.theme.textMuted
                        }
                    }

                    background: Rectangle {
                        radius: Roost.theme.radiusControl
                        color: category.highlighted && !category.muted ? Roost.theme.selectedBackground : (category.hovered ? Roost.theme.hoverBackground : "transparent")

                        // The ring of the keyboard, inside the row: the list clips.
                        Rectangle {
                            objectName: "focusRing"
                            anchors.fill: parent
                            visible: category.highlighted && (category.activeFocus || categoryList.activeFocus)
                            radius: Roost.theme.radiusControl
                            color: "transparent"
                            border.width: Roost.theme.cursorRingWidth
                            border.color: Roost.theme.focus
                        }
                    }
                }
            }
        }

        // The line between the list and the page: the height of the card.
        Rectangle {
            objectName: "categorySeparator"
            Layout.preferredWidth: 1
            Layout.fillHeight: true
            color: Roost.theme.line
        }

        ScrollView {
            id: scroll

            objectName: "settingsScroll"
            ScrollBar.vertical: ScrollBar {}
            // The least width of a page, with the room of the ring at both
            // sides: the one of the page shown, and no less than the Keys
            // rows need, so that the window does not grow when Keys is chosen.
            Layout.minimumWidth: Math.max(pages.Layout.minimumWidth, keysPage.leastWidth) + 2 * root.ringSpace + scroll.ScrollBar.vertical.width + leftPadding + rightPadding
            // The page scrolls, but it stays in sight: its title and one row of
            // a form (the window's height is the list's, when that is more).
            Layout.minimumHeight: root.pageLeastHeight
            Layout.leftMargin: Roost.theme.panelPadding
            Layout.rightMargin: Roost.theme.panelPadding
            Layout.topMargin: Roost.theme.panelPadding
            Layout.bottomMargin: Roost.theme.panelPadding
            Layout.fillWidth: true
            Layout.fillHeight: true
            contentWidth: availableWidth

            // The form is taller than the window at the default size, and the
            // keyboard goes to a control that is below the visible part: scroll
            // to it, with room for its ring.
            Connections {
                function onActiveFocusItemChanged() {
                    root.revealFocused(scroll);
                }

                target: root
            }

            Connections {
                function onFrameSwapped() {
                    root.revealUndoLine();
                }

                target: root
            }

            // A page that is not chosen is not visible, so it takes no room
            // and no key.
            ColumnLayout {
                id: pages

                objectName: "settingsPages"
                x: root.ringSpace
                // The always-on bar lies over the right edge: the right ring
                // (outside the column) stops before it.
                width: parent.width - 2 * root.ringSpace - scroll.ScrollBar.vertical.width
                spacing: 0

                Label {
                    id: settingsErrorLine

                    objectName: "settingsError"
                    Layout.fillWidth: true
                    visible: text !== ""
                    Layout.bottomMargin: visible ? 8 : 0
                    wrapMode: Text.Wrap
                    color: Roost.theme.error
                    textFormat: Text.PlainText
                    text: [root.readError, root.error].filter(s => s !== "").join("\n")
                    Accessible.role: Accessible.AlertMessage
                    Accessible.name: text

                    // The line joins the reason of a read and of a write: each
                    // is announced when it is set (`failRead`, `patchSettings`),
                    // not the whole text at each change of it.
                    function announce(message) {
                        if (message !== "") {
                            Accessible.announce(message, Accessible.Assertive);
                        }
                    }
                }

                Label {
                    objectName: "searchEmpty"
                    Layout.fillWidth: true
                    visible: root.searching && root.resultTotal === 0
                    wrapMode: Text.Wrap
                    textFormat: Text.PlainText
                    color: Roost.theme.textSecondary
                    text: 'No settings match "' + root.searchText.trim() + '"'
                }

                ColumnLayout {
                    id: appearancePage

                    objectName: "appearancePage"
                    Layout.fillWidth: true
                    visible: root.pageVisible("appearance")
                    enabled: !root.searching || root.pageShown("appearance")
                    clip: !root.pageShown("appearance")
                    Accessible.ignored: !root.pageShown("appearance")
                    Layout.maximumHeight: root.pageShown("appearance") ? Number.POSITIVE_INFINITY : 0
                    Layout.topMargin: root.pageGap("appearance")
                    spacing: Roost.theme.space

                    SectionTitle {
                        id: appearanceTitle

                        Accessible.ignored: !root.pageShown("appearance")
                        text: "Appearance"
                    }

                    SettingsGroup {
                        id: fontsGroup

                        title: "Fonts"

                        SettingRow {
                            id: fontRow

                            measureWidth: root.rowWidth
                            // A name longer than the usual width keeps its width: the window is
                            // not narrower than the box that shows it whole.
                            controlLeast: terminalFamilyBox.shownWidth > root.comboWidth ? terminalFamilyBox.shownWidth : root.comboLeast
                            title: "Terminal font"
                            help: "Used in every terminal. Monospace families are listed; any name can be typed."
                            returnTo: terminalFamilyBox
                            resetName: "terminalFamilyReset"
                            modified: root.terminalFont.family !== undefined || (root.isStored(root.settingsDocument.terminalFont) && !root.isObject(root.settingsDocument.terminalFont))
                            onReset: root.patchTerminalFont("family", null)
                            footer: [
                                SettingProblems {
                                    objectName: "terminalFontProblems"
                                    setting: "terminalFont"
                                },
                                SettingInUse {
                                    objectName: "terminalFontInUse"
                                    setting: "terminalFont"
                                    inUse: Roost.theme.terminalFont
                                }
                            ]

                            // A list of the installed monospace families, and a name can be
                            // typed: one that is not installed or not monospace keeps the
                            // line of the problem under the row.
                            RoostComboBox {
                                id: terminalFamilyBox

                                objectName: "terminalFamilyBox"
                                Accessible.name: fontRow.title
                                // As wide as the shown name asks when that is more than the
                                // usual width: the field scrolls a longer text, and its start is cut.
                                readonly property real shownWidth: Math.max(root.comboWidth, Math.ceil(formMetrics.advanceWidth(root.shownFamilyText)) + leftPadding + rightPadding + contentItem.leftPadding + contentItem.rightPadding)
                                Layout.preferredWidth: shownWidth
                                // Fills down to its least when the row is narrow, up to its width.
                                Layout.fillWidth: true
                                Layout.maximumWidth: shownWidth
                                Layout.minimumWidth: root.comboLeast
                                editable: true
                                onActivated: index => root.commitFamily(textAt(index))
                                Keys.onEscapePressed: event => {
                                    // With the list open, Escape closes the list.
                                    event.accepted = !popup.visible;
                                    if (event.accepted) {
                                        root.revertFamily();
                                    }
                                }
                                Component.onCompleted: root.showFamily()

                                Connections {
                                    function onAboutToShow() {
                                        root.openFamilies();
                                    }

                                    function onClosed() {
                                        // What came while the list was open shows now;
                                        // a text that is being typed stays.
                                        if (!(terminalFamilyBox.contentItem.activeFocus && terminalFamilyBox.editText !== terminalFamilyBox.currentText)) {
                                            root.showFamily();
                                        }
                                    }

                                    target: terminalFamilyBox.popup
                                }

                                // Leaving the box or Enter, as a field of the form.
                                Connections {
                                    function onEditingFinished() {
                                        // An untouched text is not a choice: it may be of a
                                        // family the document no longer has; show the
                                        // document instead of writing the text back.
                                        if (terminalFamilyBox.editText === root.shownFamilyText) {
                                            root.showFamily();
                                        } else {
                                            root.commitFamily(terminalFamilyBox.editText);
                                        }
                                    }

                                    target: terminalFamilyBox.contentItem
                                    ignoreUnknownSignals: true
                                }
                            }
                        }

                        SettingRow {
                            id: terminalSizeRow

                            objectName: "terminalSizeRow"
                            title: "Terminal font size"
                            help: "In points, 6-72."
                            returnTo: terminalSizeField
                            resetName: "terminalSizeReset"
                            modified: root.terminalFont.size !== undefined || (root.isStored(root.settingsDocument.terminalFont) && !root.isObject(root.settingsDocument.terminalFont))
                            onReset: root.patchTerminalFont("size", null)

                            RoostField {
                                id: terminalSizeField

                                function shown() {
                                    return String(root.terminalFont.size ?? "");
                                }

                                objectName: "terminalSizeField"
                                Accessible.name: terminalSizeRow.title
                                Layout.preferredWidth: root.fieldWidth
                                placeholderText: "default: " + Roost.theme.sizeText(Roost.theme.defaultTerminalFont)
                                onEditingFinished: {
                                    const size = root.sizeOf(text);
                                    if (size === undefined) {
                                        text = shown();
                                    } else if (String(size ?? "") !== shown()) {
                                        root.patchTerminalFont("size", size);
                                    }
                                }
                            }
                        }

                        SettingRow {
                            id: uiFamilyRow

                            controlLeast: root.comboLeast
                            title: "Window font"
                            help: "Lists, menus and settings. The terminals keep their own."
                            returnTo: uiFamilyBox
                            resetName: "uiFamilyReset"
                            modified: root.settingsDocument.uiFont !== undefined
                            onReset: root.patchSettings({
                                "uiFont": null
                            })
                            footer: [
                                SettingProblems {
                                    objectName: "uiFontProblems"
                                    setting: "uiFont"
                                },
                                SettingInUse {
                                    objectName: "uiFamilyInUse"
                                    setting: "uiFont"
                                    inUse: Roost.theme.uiFont
                                }
                            ]

                            // All installed families, not only the monospace ones.
                            RoostComboBox {
                                id: uiFamilyBox

                                objectName: "uiFamilyBox"
                                Accessible.name: uiFamilyRow.title
                                Layout.preferredWidth: root.comboWidth
                                // Fills down to its least when the row is narrow, up to its width.
                                Layout.fillWidth: true
                                Layout.maximumWidth: root.comboWidth
                                Layout.minimumWidth: root.comboLeast
                                onActivated: index => root.commitUiFamily(index)
                                Component.onCompleted: root.showUiFamily()

                                Connections {
                                    function onAboutToShow() {
                                        // The list is read when it opens, the first
                                        // time since the window was opened.
                                        if (root.uiFamilies.length === 0) {
                                            root.uiFamilies = Roost.theme.fontFamilies();
                                        }
                                        root.showUiFamily();
                                    }

                                    function onClosed() {
                                        root.showUiFamily();
                                    }

                                    target: uiFamilyBox.popup
                                }
                            }
                        }

                        SettingRow {
                            id: uiSizeRow

                            objectName: "uiSizeRow"
                            title: "Window font size"
                            help: "In points, 6-72."
                            returnTo: uiSizeField
                            resetName: "uiSizeReset"
                            modified: root.settingsDocument.uiFontSize !== undefined
                            onReset: root.patchSettings({
                                "uiFontSize": null
                            })
                            footer: [
                                SettingProblems {
                                    objectName: "uiFontSizeProblems"
                                    setting: "uiFontSize"
                                },
                                SettingInUse {
                                    objectName: "uiFontInUse"
                                    setting: "uiFontSize"
                                    inUse: Roost.theme.uiFont
                                }
                            ]

                            RoostField {
                                id: uiSizeField

                                function shown() {
                                    return String(root.settingsDocument.uiFontSize ?? "");
                                }

                                objectName: "uiSizeField"
                                Accessible.name: uiSizeRow.title
                                Layout.preferredWidth: root.fieldWidth
                                placeholderText: "default: " + Roost.theme.sizeText(Roost.theme.defaultUiFont)
                                onEditingFinished: {
                                    const size = root.sizeOf(text);
                                    if (size === undefined) {
                                        text = shown();
                                    } else if (String(size ?? "") !== shown()) {
                                        root.patchSettings({
                                            "uiFontSize": size
                                        });
                                    }
                                }
                            }
                        }
                    }

                    SettingsGroup {
                        title: "Terminal"

                        SettingRow {
                            id: scrollbackRow

                            title: "Shell scrollback lines"
                            help: "History kept by each shell, 0-100000. A lower value drops the oldest lines of open shells."
                            returnTo: shellScrollbackField
                            resetName: "shellScrollbackLinesReset"
                            modified: root.settingsDocument.shellScrollbackLines !== undefined
                            onReset: root.patchSettings({
                                "shellScrollbackLines": null
                            })
                            footer: Label {
                                objectName: "shellScrollbackLinesProblems"
                                Layout.fillWidth: true
                                visible: text !== ""
                                wrapMode: Text.Wrap
                                font: Roost.theme.metaFont
                                color: Roost.theme.warning
                                text: Roost.shellScrollbackProblem
                            }

                            RoostField {
                                id: shellScrollbackField

                                function shown() {
                                    return String(root.settingsDocument.shellScrollbackLines ?? "");
                                }

                                objectName: "shellScrollbackLinesField"
                                Accessible.name: scrollbackRow.title
                                Layout.preferredWidth: root.fieldWidth
                                placeholderText: "default: 10000"
                                onEditingFinished: {
                                    const trimmed = text.trim();
                                    if (trimmed !== "" && !/^\d+$/.test(trimmed)) {
                                        text = shown();
                                    } else if (trimmed !== shown()) {
                                        root.patchSettings({
                                            "shellScrollbackLines": trimmed === "" ? null : Number(trimmed)
                                        });
                                    }
                                }
                            }
                        }

                        SettingRow {
                            id: shellIntegrationRow

                            title: "Shell integration"
                            help: "zsh, bash and fish report their directory, so a shell panel follows cd. New shells only."
                            returnTo: shellIntegrationSwitch
                            resetName: "shellIntegrationReset"
                            modified: root.settingsDocument.shellIntegration !== undefined
                            onReset: root.patchSettings({
                                "shellIntegration": null
                            })

                            RoostSwitch {
                                id: shellIntegrationSwitch

                                objectName: "shellIntegrationSwitch"
                                Accessible.name: shellIntegrationRow.title
                                checked: false
                                onToggled: root.patchSettings({
                                    "shellIntegration": checked
                                })
                            }
                        }
                    }

                    SettingsGroup {
                        title: "Colors"

                        SettingRow {
                            id: themeRow

                            controlLeast: root.comboLeast
                            objectName: "themeRow"
                            // One theme is no choice.
                            visible: root.themeIds.length > 1
                            title: "Theme"
                            help: "Colors of the window and the terminals."
                            modified: root.settingsDocument.theme !== undefined
                            returnTo: themeBox
                            resetName: "themeReset"
                            onReset: root.patchSettings({
                                "theme": null
                            })

                            RoostComboBox {
                                id: themeBox

                                objectName: "themeBox"
                                Accessible.name: themeRow.title
                                Layout.preferredWidth: root.comboWidth
                                // Fills down to its least when the row is narrow, up to its width.
                                Layout.fillWidth: true
                                Layout.maximumWidth: root.comboWidth
                                Layout.minimumWidth: root.comboLeast
                                model: root.themeIds
                                onActivated: root.patchSettings({
                                    "theme": currentText
                                })
                            }
                        }

                        SettingRow {
                            id: focusRow

                            title: "Focus ring color"
                            help: "Outline of the control that the keyboard is on."
                            returnTo: focusPresetBox
                            resetName: "focusColorReset"
                            modified: root.isStored(root.settingsDocument.focusColor)
                            onReset: root.patchSettings({
                                "focusColor": null
                            })
                            footer: [
                                // always shown with the preset box: a click on one is the whole
                                // choice, whichever preset is on (it makes the preset Custom).
                                // The colour in force is marked; the field above takes any other.
                                Flow {
                                    id: swatchRow

                                    // The row is one stop of Tab, as a radio group: the swatch that
                                    // has the keyboard is the stop while it has it, otherwise the
                                    // colour in force (the first if none of the swatches is).
                                    readonly property int entry: {
                                        for (let i = 0; i < swatches.count; ++i) {
                                            if (swatches.itemAt(i)?.inForce) {
                                                return i;
                                            }
                                        }
                                        return 0;
                                    }
                                    property int focused: -1

                                    // Moves the keyboard to the swatch of the next row up (-1) or
                                    // down (1), the nearest in x; nothing if there is no such row.
                                    function moveRow(from, direction) {
                                        const here = swatches.itemAt(from);
                                        let rowY = null;
                                        for (let i = 0; i < swatches.count; ++i) {
                                            const y = swatches.itemAt(i).y;
                                            if ((y - here.y) * direction > 0 && (rowY === null || (y - rowY) * direction < 0)) {
                                                rowY = y;
                                            }
                                        }
                                        let best = null;
                                        for (let i = 0; i < swatches.count && rowY !== null; ++i) {
                                            const item = swatches.itemAt(i);
                                            if (item.y === rowY && (best === null || Math.abs(item.x - here.x) < Math.abs(best.x - here.x))) {
                                                best = item;
                                            }
                                        }
                                        if (best !== null) {
                                            best.forceActiveFocus(Qt.TabFocusReason);
                                        }
                                    }

                                    function moveAlong(from, step) {
                                        const item = swatches.itemAt(from + step);
                                        if (item) {
                                            item.forceActiveFocus(Qt.TabFocusReason);
                                        }
                                    }

                                    objectName: "focusSwatches"
                                    Accessible.role: Accessible.Grouping
                                    Accessible.name: focusRow.title
                                    Layout.fillWidth: true
                                    spacing: Roost.theme.space + Roost.theme.cursorRingWidth

                                    Repeater {
                                        id: swatches

                                        model: Roost.theme.focusSwatches

                                        delegate: AbstractButton {
                                            id: swatch

                                            required property int index
                                            required property string modelData
                                            readonly property bool inForce: Qt.colorEqual(Roost.theme.focus, modelData)
                                            // The presets are named as the box names them.
                                            readonly property string presetName: modelData.toLowerCase() === Roost.theme.focusBaseText.toLowerCase() ? "Base" : modelData.toLowerCase() === Roost.theme.focusContrastText.toLowerCase() ? "Contrast" : ""

                                            objectName: "focusSwatch" + index
                                            implicitWidth: Roost.theme.iconButtonSize
                                            implicitHeight: Roost.theme.iconButtonSize
                                            activeFocusOnTab: swatchRow.focused === index || (swatchRow.focused < 0 && swatchRow.entry === index)
                                            onActiveFocusChanged: {
                                                if (activeFocus) {
                                                    swatchRow.focused = index;
                                                } else if (swatchRow.focused === index) {
                                                    swatchRow.focused = -1;
                                                }
                                            }
                                            // Arrows move inside the row; Space and Enter pick.
                                            Keys.onLeftPressed: swatchRow.moveAlong(index, -1)
                                            Keys.onRightPressed: swatchRow.moveAlong(index, 1)
                                            Keys.onUpPressed: swatchRow.moveRow(index, -1)
                                            Keys.onDownPressed: swatchRow.moveRow(index, 1)
                                            // A held Enter repeats: one pick per press.
                                            Keys.onReturnPressed: event => {
                                                if (!event.isAutoRepeat) {
                                                    clicked();
                                                }
                                            }
                                            Keys.onEnterPressed: event => {
                                                if (!event.isAutoRepeat) {
                                                    clicked();
                                                }
                                            }
                                            Accessible.role: Accessible.RadioButton
                                            Accessible.name: presetName === "" ? modelData : presetName + " (" + modelData + ")"
                                            Accessible.description: root.focusColor.preset === "custom" ? "" : "Picking it makes the preset Custom"
                                            Accessible.checkable: true
                                            Accessible.checked: inForce
                                            onClicked: root.pickFocusColor(modelData)

                                            background: Rectangle {
                                                radius: width / 2
                                                color: swatch.modelData
                                                border.width: 1
                                                border.color: Roost.theme.line

                                                // The colour in force: a ring of the surface inside.
                                                Rectangle {
                                                    anchors.fill: parent
                                                    anchors.margins: Roost.theme.spaceSmall
                                                    visible: swatch.inForce
                                                    radius: width / 2
                                                    color: "transparent"
                                                    border.width: 2
                                                    border.color: Roost.theme.surface
                                                }

                                                // The ring of the focus, outside with a gap of 2 px.
                                                Rectangle {
                                                    anchors.fill: parent
                                                    anchors.margins: -(2 + Roost.theme.cursorRingWidth)
                                                    visible: swatch.visualFocus
                                                    radius: width / 2
                                                    color: "transparent"
                                                    border.width: Roost.theme.cursorRingWidth
                                                    border.color: Roost.theme.focus
                                                }
                                            }
                                        }
                                    }
                                },
                                SettingProblems {
                                    objectName: "focusColorProblems"
                                    setting: "focusColor"
                                }
                            ]

                            RoostComboBox {
                                id: focusPresetBox

                                objectName: "focusPresetBox"
                                Accessible.name: focusRow.title
                                Layout.preferredWidth: Math.max(root.fieldWidth, widestWidth)
                                model: ["Base", "Contrast", "Custom"]
                                onActivated: index => {
                                    const preset = root.focusPresets[index];
                                    // Custom starts from the colour the ring has now.
                                    root.patchSettings({
                                        "focusColor": preset === "custom" && root.focusColor.custom === undefined ? {
                                            "preset": preset,
                                            "custom": String(Roost.theme.focus)
                                        } : {
                                            "preset": preset
                                        }
                                    });
                                }
                            }

                            // The colour of the two presets, from the theme.
                            Label {
                                objectName: "focusPresetColor"
                                visible: root.focusColor.preset !== "custom"
                                color: Roost.theme.textMuted
                                text: String(root.focusColor.preset === "contrast" ? Roost.theme.focusContrastText : Roost.theme.focusBaseText)
                            }

                            // Any colour that the swatches below do not have: a hex field.
                            // What is typed is written; a colour that is hard to read is a
                            // warning of the theme below the field, and what is not a
                            // colour a reason.
                            RoostField {
                                id: focusCustomField

                                function shown() {
                                    return root.focusColor.custom ?? "";
                                }

                                objectName: "focusCustomField"
                                Accessible.name: focusRow.title + " (custom)"
                                visible: root.focusColor.preset === "custom"
                                Layout.preferredWidth: 110
                                placeholderText: "#rrggbb"
                                onEditingFinished: {
                                    const color = text.trim() === "" ? null : text.trim();
                                    if ((color ?? "") !== shown()) {
                                        root.patchFocusColor("custom", color);
                                    }
                                }
                            }
                        }
                    }
                }

                ColumnLayout {
                    id: updatesPage

                    objectName: "updatesPage"
                    Layout.fillWidth: true
                    visible: root.pageVisible("updates")
                    enabled: !root.searching || root.pageShown("updates")
                    clip: !root.pageShown("updates")
                    Accessible.ignored: !root.pageShown("updates")
                    Layout.maximumHeight: root.pageShown("updates") ? Number.POSITIVE_INFINITY : 0
                    Layout.topMargin: root.pageGap("updates")
                    spacing: Roost.theme.space

                    SectionTitle {
                        Accessible.ignored: !root.pageShown("updates")
                        text: "Updates"
                    }

                    SettingsGroup {
                        title: "Updates"

                        SettingRow {
                            id: updatesCheckRow

                            title: "Check for updates"
                            help: "Look for a new version of roost."
                            returnTo: updatesCheckSwitch
                            resetName: "updatesCheckReset"
                            modified: !root.updatesCheck
                            onReset: root.patchSettings({
                                "updates": {
                                    "check": null
                                }
                            })

                            RoostSwitch {
                                id: updatesCheckSwitch

                                objectName: "updatesCheckSwitch"
                                Accessible.name: updatesCheckRow.title
                                checked: true
                                onToggled: root.patchSettings({
                                    "updates": {
                                        "check": checked
                                    }
                                })
                            }
                        }

                        SettingRow {
                            id: updatesBetaRow

                            objectName: "updatesBetaRow"
                            present: root.betaBuildsAvailable
                            title: "Beta builds"
                            help: "Also offer test builds of trunk."
                            returnTo: updatesBetaSwitch
                            resetName: "updatesBetaReset"
                            modified: root.updatesBeta
                            onReset: root.patchSettings({
                                "updates": {
                                    "beta": null
                                }
                            })

                            RoostSwitch {
                                id: updatesBetaSwitch

                                objectName: "updatesBetaSwitch"
                                Accessible.name: updatesBetaRow.title
                                checked: false
                                onToggled: root.patchSettings({
                                    "updates": {
                                        "beta": checked
                                    }
                                })
                            }
                        }

                        // The check, under both switches: a round asks for the
                        // release and, with "Beta builds" on, for the beta too.
                        // Under the button what the round found; "Checking…"
                        // while one runs. The line is always in the layout,
                        // empty when there is nothing to say, so that the page
                        // does not jump.
                        SettingRow {
                            objectName: "updatesCheckRow"
                            title: "Check now"
                            help: "Asks for the release and, with beta builds on, for the beta."
                            footer: Label {
                                objectName: "updatesCheckResult"
                                Layout.fillWidth: true
                                wrapMode: Text.Wrap
                                font: Roost.theme.metaFont
                                color: Roost.theme.textMuted
                                textFormat: Text.PlainText
                                text: Roost.updates.checking ? "Checking…" : Roost.updates.checkResult

                                Accessible.role: Accessible.StaticText
                                Accessible.name: text
                                // The result of a round is heard when it comes;
                                // "Checking…" is not a result, and one that the
                                // page was made with is not news.
                                property bool announcing: false

                                Component.onCompleted: announcing = true
                                onTextChanged: shown => {
                                    if (announcing && shown !== "" && !Roost.updates.checking) {
                                        Accessible.announce(shown, Accessible.Polite);
                                    }
                                }
                            }

                            FormButton {
                                objectName: "updatesCheckNowButton"
                                // Not off while a round runs: a press then asks for
                                // nothing (checkNow), and the button keeps the
                                // keyboard focus a disabled one would lose.
                                enabled: Roost.updates.enabled
                                text: "Check Updates"
                                onClicked: Roost.updates.checkNow()
                            }
                        }

                        // A newer release, shown whether the strip of the window
                        // was dismissed or not (design.md §17). An install in
                        // work keeps the row, as it keeps the strip.
                        SettingRow {
                            id: updatesOfferRow

                            objectName: "updatesOfferRow"
                            present: Roost.updates.newest !== "" || Roost.updates.installBusy
                            title: "Update"
                            help: Roost.updates.newest !== "" ? "A newer roost is out. Dismissing it in the window does not hide it here." : ""
                            footer: [
                                UpdateStatus {
                                    objectName: "updatesOfferText"

                                    Layout.fillWidth: true
                                },
                                // The buttons of the offer, under its text and
                                // at the right edge.
                                RowLayout {
                                    objectName: "updatesOfferButtons"
                                    Layout.fillWidth: true
                                    visible: updatesOfferRow.visible && (Roost.updates.canInstall || Roost.updates.url !== "")
                                    spacing: Roost.theme.space

                                    Item {
                                        Layout.fillWidth: true
                                    }

                                    FormButton {
                                        objectName: "updatesInstallButton"
                                        visible: Roost.updates.canInstall
                                        // Not off while the install runs: a press then asks
                                        // for nothing (install), and the button keeps the
                                        // keyboard focus a disabled one would lose.
                                        primary: true
                                        text: "Install and restart"
                                        onClicked: Roost.updates.install()
                                    }

                                    FormButton {
                                        objectName: "updatesReleaseButton"
                                        visible: Roost.updates.url !== ""
                                        text: "Release page"
                                        onClicked: {
                                            const page = Roost.updates.url;
                                            root.releaseOpened(page);
                                            if (root.opensUrls) {
                                                Qt.openUrlExternally(page);
                                            }
                                        }
                                    }
                                }
                            ]
                        }
                    }
                }

                ColumnLayout {
                    id: pluginsPage

                    objectName: "pluginsPage"
                    Layout.fillWidth: true
                    visible: root.pageVisible("plugins")
                    enabled: !root.searching || root.pageShown("plugins")
                    clip: !root.pageShown("plugins")
                    Accessible.ignored: !root.pageShown("plugins")
                    Layout.maximumHeight: root.pageShown("plugins") ? Number.POSITIVE_INFINITY : 0
                    Layout.topMargin: root.pageGap("plugins")
                    spacing: Roost.theme.space

                    SectionTitle {
                        Accessible.ignored: !root.pageShown("plugins")
                        text: "Plugins"
                    }

                    // Until the document is read the page has no rows: it says
                    // so (21-ui.md, "Пустое и загрузка"), not nothing.
                    Label {
                        objectName: "pluginsLoading"
                        Layout.fillWidth: true
                        visible: !root.documentKnown && root.readError === ""
                        font: Roost.theme.metaFont
                        color: Roost.theme.textMuted
                        text: "Loading…"
                    }

                    // The plugins that wait for a restart of roostd, in the
                    // colours of the banner of the main window (design.md §18).
                    // It stays while the restart runs: the page has no rows
                    // then (the document is read again), so the callout is
                    // not tied to them.
                    Rectangle {
                        objectName: "pluginsRestartCallout"
                        Layout.fillWidth: true
                        visible: root.turningOff.length + root.turningOn.length > 0 || root.restarting
                        implicitHeight: calloutRow.implicitHeight + 16
                        radius: Roost.theme.radiusControl
                        color: Roost.theme.bannerBackground

                        // A warning sign, the texts, and the button at the
                        // right edge.
                        RowLayout {
                            id: calloutRow

                            anchors.fill: parent
                            anchors.margins: Roost.theme.space
                            spacing: 10 // grid-exception: 18-style.md, callout of plugins

                            // Tabler Icons' alert-triangle (THIRD_PARTY_LICENSES),
                            // its colours in the file: it reads on any theme.
                            Image {
                                objectName: "pluginsRestartSign"
                                Layout.alignment: Qt.AlignTop
                                Layout.preferredWidth: 24
                                Layout.preferredHeight: 24
                                source: "icons/warning.svg"
                                sourceSize: Qt.size(24 * Screen.devicePixelRatio, 24 * Screen.devicePixelRatio)
                                fillMode: Image.PreserveAspectFit
                            }

                            ColumnLayout {
                                id: calloutColumn

                                Layout.fillWidth: true
                                Layout.alignment: Qt.AlignTop
                                spacing: Roost.theme.space

                                Label {
                                    objectName: "pluginsRestartText"
                                    Layout.fillWidth: true
                                    wrapMode: Text.Wrap
                                    color: Roost.theme.bannerText
                                    text: root.restarting ? "Restarting roostd…" : root.pluginChangeText()
                                }

                                Label {
                                    objectName: "pluginsRestartCost"
                                    Layout.fillWidth: true
                                    visible: !root.restarting
                                    wrapMode: Text.Wrap
                                    color: Roost.theme.bannerText
                                    text: "Restarting closes the terminals and agents that run in roostd (shells, Codex). Claude sessions keep running and the window reconnects to them."
                                }

                                Label {
                                    objectName: "pluginsRestartFailure"
                                    Layout.fillWidth: true
                                    // Shown when a restart has ended in a failure.
                                    // Each such end is heard, also one with the
                                    // words of the one before (a restart that
                                    // runs hides the line between them); a page
                                    // made with a failure on it is not news.
                                    readonly property bool failedNow: root.restartFailure !== "" && !root.restarting
                                    property bool announcing: false

                                    visible: failedNow
                                    wrapMode: Text.Wrap
                                    color: Roost.theme.error
                                    text: root.restartFailure
                                    Accessible.role: Accessible.AlertMessage
                                    Accessible.name: text
                                    Component.onCompleted: announcing = true
                                    onFailedNowChanged: {
                                        if (announcing && failedNow) {
                                            Accessible.announce(text, Accessible.Assertive);
                                        }
                                    }
                                }

                                Label {
                                    objectName: "pluginsRestartHint"
                                    Layout.fillWidth: true
                                    visible: !root.restartable
                                    wrapMode: Text.Wrap
                                    color: Roost.theme.bannerText
                                    text: "This window does not start roostd (--no-spawn), so it cannot restart it. Stop roostd and start it again yourself."
                                }
                            }

                            FormButton {
                                id: pluginsRestartButton

                                objectName: "pluginsRestartButton"
                                Layout.alignment: Qt.AlignVCenter | Qt.AlignRight
                                // Not while the switch is being written: roostd
                                // would go before the file has the change.
                                enabled: root.restartable && !root.restarting && root.pendingDisabled === null
                                text: "Restart roostd"
                                onClicked: restartDialog.ask(pluginsRestartButton)
                            }
                        }
                    }

                    SettingsGroup {
                        objectName: "pluginsGroup"
                        visible: root.documentKnown
                        title: "Installed"
                        help: "A plugin that is off is not loaded. A change applies after roostd restarts."

                        Repeater {
                            id: pluginRows

                            model: root.pluginIds

                            delegate: SettingRow {
                                id: pluginRow

                                required property string modelData

                                // The plugin is on and the window needs it: the switch is off
                                // (disabled). Worked out by `sync` and by a switch on, after
                                // the keyboard has left the switch (a disabled item drops it).
                                property bool locked: false

                                function sync() {
                                    pluginSwitch.checked = root.pluginOn(modelData);
                                    locked = root.requiredPlugins.includes(modelData) && pluginSwitch.checked;
                                }

                                objectName: "pluginRow"
                                titleName: "pluginName"
                                helpName: "pluginId"
                                resetName: "pluginReset"
                                title: root.pluginName(modelData)
                                // The id, when the name is not it (case aside).
                                help: root.pluginName(modelData).toLowerCase() === modelData.toLowerCase() ? "" : modelData
                                // A plugin is on by default: off is a change.
                                modified: !root.pluginOn(modelData) && !root.requiredPlugins.includes(modelData)
                                returnTo: pluginSwitch
                                onReset: {
                                    root.setPluginOn(modelData, true);
                                    sync();
                                }
                                footer: Label {
                                    objectName: "pluginNote"
                                    Layout.fillWidth: true
                                    visible: text !== ""
                                    wrapMode: Text.Wrap
                                    font: Roost.theme.metaFont
                                    color: Roost.theme.textMuted
                                    text: root.pluginNote(pluginRow.modelData)
                                }

                                // The manifest says `experimental: true`.
                                Label {
                                    objectName: "pluginExperimental"
                                    visible: root.pluginExperimental(pluginRow.modelData)
                                    color: Roost.theme.textMuted
                                    font: Roost.theme.metaFont
                                    text: "experimental"
                                }

                                RoostSwitch {
                                    id: pluginSwitch

                                    objectName: "pluginSwitch"
                                    // As high as the reset button of the row, not as a
                                    // switch of a form: a row of a name is not taller.
                                    minHeight: Roost.theme.iconButtonSize
                                    // A plugin that the window needs cannot be switched
                                    // off; one that a hand edit already switched off can
                                    // be switched on.
                                    enabled: !pluginRow.locked
                                    Accessible.name: root.pluginName(pluginRow.modelData)
                                    Accessible.description: root.pluginNote(pluginRow.modelData)
                                    onToggled: {
                                        root.setPluginOn(pluginRow.modelData, checked);
                                        if (root.requiredPlugins.includes(pluginRow.modelData) && checked) {
                                            // The switch goes off (locked) and takes the
                                            // keyboard with it, when it has it.
                                            if (pluginSwitch.activeFocus) {
                                                categoryList.forceActiveFocus(Qt.TabFocusReason);
                                            }
                                            pluginRow.locked = true;
                                        }
                                    }
                                }

                                Component.onCompleted: sync()
                            }
                        }
                    }
                }

                Repeater {
                    id: pluginRepeater

                    model: root.settingsPages

                    delegate: ColumnLayout {
                        id: section

                        required property var modelData
                        readonly property string pluginId: modelData.pluginId

                        objectName: "pluginSettings"
                        Layout.fillWidth: true
                        visible: root.pageVisible("plugin:" + pluginId)
                        enabled: !root.searching || root.pageShown("plugin:" + pluginId)
                        clip: !root.pageShown("plugin:" + pluginId)
                        Accessible.ignored: !root.pageShown("plugin:" + pluginId)
                        Layout.maximumHeight: root.pageShown("plugin:" + pluginId) ? Number.POSITIVE_INFINITY : 0
                        Layout.topMargin: root.pageGap("plugin:" + pluginId)
                        spacing: Roost.theme.space

                        SectionTitle {
                            Accessible.ignored: !root.pageShown("plugin:" + section.pluginId)
                            text: root.pluginTitle(section.pluginId)
                        }

                        Item {
                            id: host

                            property Item page: section.modelData.page
                            // False while a query collapses the page: it is
                            // `visible` then, for its rows to be found, and
                            // does no work for the screen (ChatSettings.onScreen).
                            readonly property bool searchShown: !root.searching || root.pageShown("plugin:" + section.pluginId)

                            function attach() {
                                if (page === null) {
                                    return;
                                }
                                page.parent = host;
                                page.anchors.fill = host;
                            }

                            Layout.fillWidth: true
                            // A page that declares a least width keeps it; one that
                            // declares nothing asks for none.
                            Layout.minimumWidth: page ? Math.max(0, page.Layout.minimumWidth) : 0
                            implicitHeight: page ? page.implicitHeight : 0
                            onPageChanged: attach()
                            Component.onCompleted: attach()
                            // The loader deletes the page; not with this item.
                            Component.onDestruction: {
                                if (page !== null) {
                                    page.parent = null;
                                }
                            }
                        }
                    }
                }

                ColumnLayout {
                    id: keysPage

                    // The rows of the page, in the order of the groups.
                    function entries() {
                        void keysPage.rowsMade;
                        const found = [];
                        for (let g = 0; g < groupRepeater.count; ++g) {
                            const group = groupRepeater.itemAt(g);
                            for (let at = 0; group && at < group.rowRepeater.count; ++at) {
                                const row = group.rowRepeater.itemAt(at);
                                if (row) {
                                    found.push(row);
                                }
                            }
                        }
                        return found;
                    }

                    // The widest key chip (its text, the mark of the user and
                    // the ×) of all the rows: the keys column of each row is
                    // no narrower, so that its columns are the same in every
                    // row and no chip is cut or goes under a button. The rows
                    // are counted to read them again when they are made anew.
                    readonly property real chipMinimum: entries().reduce((widest, row) => Math.max(widest, row.chipMinimum), 0)
                    // The least width of a row: the text, or the keys and the
                    // buttons, whichever is wider, as the row narrows.
                    readonly property real leastWidth: entries().reduce((widest, row) => Math.max(widest, row.leastWidth), 0)
                    // The width of the keys column, the same in every row, so
                    // that the keys start at one x: what the row with most keys
                    // needs on one line, no more than the page leaves after the
                    // text (its least), the place of Reset and Add key, and no
                    // less than the widest chip.
                    readonly property real keysWidth: {
                        const rows = entries();
                        const wanted = rows.reduce((most, row) => Math.max(most, row.chipsWidth), 0);
                        const fixed = rows.reduce((most, row) => Math.max(most, row.fixedWidth), 0);
                        return Math.max(keysPage.chipMinimum, Math.min(wanted, keysPage.width - fixed));
                    }
                    property int rowsMade: 0

                    objectName: "keysPage"
                    Layout.fillWidth: true
                    visible: root.pageVisible("keys")
                    enabled: !root.searching || root.pageShown("keys")
                    clip: !root.pageShown("keys")
                    Accessible.ignored: !root.pageShown("keys")
                    Layout.maximumHeight: root.pageShown("keys") ? Number.POSITIVE_INFINITY : 0
                    Layout.topMargin: root.pageGap("keys")
                    spacing: Roost.theme.space

                    SectionTitle {
                        id: keysTitle

                        Accessible.ignored: !root.pageShown("keys")
                        text: "Keys"
                    }

                    // The page opened from the search: the commands that it
                    // found, and the way back to all of them.
                    RowLayout {
                        objectName: "keysFilterLine"
                        Layout.fillWidth: true
                        visible: root.keysFilter !== "" && !root.searching
                        spacing: Roost.theme.space

                        Label {
                            objectName: "keysFilterText"
                            Layout.fillWidth: true
                            wrapMode: Text.Wrap
                            textFormat: Text.PlainText
                            color: Roost.theme.textSecondary
                            text: (root.keyGroups.length === 0 ? "No commands match " : "Commands matching ") + '"' + root.keysFilter.trim() + '"'
                        }

                        FormButton {
                            objectName: "keysFilterClear"
                            text: "Show all"
                            onClicked: {
                                root.keysFilter = "";
                                // The line goes with the filter, and the keyboard
                                // with it: to the list, which is always there.
                                categoryList.forceActiveFocus(Qt.TabFocusReason);
                            }
                        }
                    }

                    // With a query: the commands that it finds, by name and
                    // key, and the button that opens Keys on them.
                    Item {
                        id: keysResults

                        readonly property bool current: root.activeResult === keysResults

                        objectName: "keysResults"
                        Layout.fillWidth: true
                        visible: root.searching && root.keyMatches.length > 0
                        implicitHeight: resultsColumn.implicitHeight

                        ColumnLayout {
                            id: resultsColumn

                            anchors.fill: parent
                            spacing: Roost.theme.space

                            Label {
                                Layout.fillWidth: true
                                color: Roost.theme.text
                                font: Roost.theme.groupFont
                                text: "Commands"
                                Accessible.role: Accessible.Heading
                            }

                            // A card, as the rows above it have.
                            Rectangle {
                                Layout.fillWidth: true
                                implicitHeight: linesColumn.implicitHeight + 2 * root.resultPadding + 2
                                radius: Roost.theme.radiusCard
                                color: Roost.theme.surface
                                border.width: 1
                                border.color: Roost.theme.line

                                // The cursor of the results: the fill of a selected
                                // row; the ring is the keyboard's, and it is in the field.
                                Rectangle {
                                    objectName: "keysResultsCursor"
                                    anchors.fill: parent
                                    anchors.margins: 1
                                    visible: keysResults.current
                                    radius: Roost.theme.radiusControl
                                    color: Roost.theme.selectedBackground
                                }

                                ColumnLayout {
                                    id: linesColumn

                                    anchors.fill: parent
                                    anchors.margins: root.resultPadding + 1
                                    spacing: Roost.theme.spaceSmall

                                    Repeater {
                                        model: root.keyMatches.slice(0, 6)

                                        delegate: Label {
                                            required property var modelData

                                            objectName: "keysResultLine"
                                            Layout.fillWidth: true
                                            wrapMode: Text.Wrap
                                            textFormat: Text.RichText
                                            text: root.markup(modelData.title) + (modelData.keys.length > 0 ? '  <small><font color="' + String(Roost.theme.textMuted) + '">' + root.markup(modelData.keys.map(key => key.text).join(", ")) + "</font></small>" : "")
                                            Accessible.name: modelData.title + (modelData.keys.length > 0 ? ", " + modelData.keys.map(key => key.text).join(", ") : "")
                                        }
                                    }

                                    FormButton {
                                        objectName: "keysShowButton"
                                        text: "Show " + root.keyMatches.length + " in Keys"
                                        onClicked: root.openKeysFiltered()
                                    }
                                }
                            }
                        }
                    }

                    // Option as Alt is a key setting, on macOS only.
                    SettingsGroup {
                        id: optionAsAltGroup

                        objectName: "optionAsAltGroup"
                        // Not on the page that the search opened: it shows
                        // the commands.
                        visible: Qt.platform.os === "osx" && root.keysFilter === ""
                        title: "Terminal"

                        SettingRow {
                            id: optionAsAltRow

                            measureWidth: root.rowWidth
                            controlLeast: root.comboLeast
                            objectName: "optionAsAltRow"
                            present: Qt.platform.os === "osx"
                            title: "Option as Alt"
                            help: "Which Option keys type Alt in the terminal: Option+B sends Alt+B. Off types the characters of the layout."
                            returnTo: optionAsAltBox
                            resetName: "optionAsAltReset"
                            modified: root.settingsDocument.macosOptionAsAlt !== undefined
                            onReset: root.patchSettings({
                                "macosOptionAsAlt": null
                            })
                            footer: SettingProblems {
                                objectName: "optionAsAltProblems"
                                setting: "macosOptionAsAlt"
                            }

                            RoostComboBox {
                                id: optionAsAltBox

                                objectName: "optionAsAltBox"
                                Accessible.name: optionAsAltRow.title
                                Layout.preferredWidth: root.comboWidth
                                // Fills down to its least when the row is narrow, up to its width.
                                Layout.fillWidth: true
                                Layout.maximumWidth: root.comboWidth
                                Layout.minimumWidth: root.comboLeast
                                model: ["Off", "Left Option", "Right Option", "Both"]
                                onActivated: index => root.patchSettings({
                                        "macosOptionAsAlt": root.optionAsAltModes[index]
                                    })
                            }
                        }
                    }

                    SettingsGroup {
                        id: keymapGroup

                        visible: root.keysFilter === ""
                        title: "Keymap file"

                        SettingRow {
                            id: keymapRow

                            measureWidth: root.rowWidth
                            title: "keymap.json"
                            help: "Add a key to a command, take one off, or reset the command to the keys of its plugin. The window asks roostd to write the file: it is rewritten as indented JSON, so its formatting is not kept, and a file that is not valid JSON is left alone."

                            FormButton {
                                objectName: "openKeymapButton"
                                text: "Open keymap.json"
                                onClicked: root.openKeymap()
                            }
                        }
                    }

                    Label {
                        objectName: "keysStatus"
                        Layout.fillWidth: true
                        visible: root.keysWriting
                        color: Roost.theme.textMuted
                        text: "Saving the keys\u2026"
                        // A status, heard when it shows.
                        onVisibleChanged: {
                            if (visible) {
                                Accessible.announce(text, Accessible.Polite);
                            }
                        }
                    }

                    Label {
                        objectName: "keysError"
                        Layout.fillWidth: true
                        visible: text !== ""
                        wrapMode: Text.Wrap
                        color: Roost.theme.error
                        textFormat: Text.PlainText
                        text: root.keysError
                        Accessible.role: Accessible.AlertMessage
                        Accessible.name: text
                        // As the warning of the dialog: heard when it appears.
                        onTextChanged: shown => {
                            if (shown !== "") {
                                Accessible.announce(shown, Accessible.Assertive);
                            }
                        }
                    }

                    // The outcome of "Reset", which cannot be taken back by a
                    // second look at the file: the line stays (it does not fade,
                    // it is the only way back) until the next change of the keys
                    // or the closing of the window. It stands under the row that
                    // was reset, where the action was (design.md §19,
                    // "Сообщения"); one made at a time, so that there is one
                    // line to find.
                    Component {
                        id: keysUndoLine

                        RowLayout {
                            objectName: "keysUndoLine"
                            spacing: Roost.theme.space

                            Component.onCompleted: root.keysUndoItem = this

                            Label {
                                objectName: "keysUndoText"
                                Layout.fillWidth: true
                                wrapMode: Text.Wrap
                                color: Roost.theme.textSecondary
                                text: root.keysUndo === null ? "" : "Keys of " + root.keysUndo.title + " reset"
                            }

                            FormButton {
                                objectName: "keysUndoButton"
                                text: "Undo"
                                enabled: !root.keysWriting
                                Accessible.name: root.keysUndo === null ? "Undo" : "Undo the reset of the keys of " + root.keysUndo.title
                                onClicked: root.undoResetKeys()
                            }
                        }
                    }

                    // The row of the reset is gone (it had only keys of the
                    // user): the line is at the head of the list.
                    Loader {
                        Layout.fillWidth: true
                        active: root.keysUndo !== null && !root.keyRows.some(row => root.isUndoRow(row))
                        visible: active
                        sourceComponent: keysUndoLine
                    }

                    // One group for each category of the commands, a row for
                    // each command (and each `args` and `when` of it). The
                    // page reads the measures of the rows from here.
                    Repeater {
                        id: groupRepeater

                        model: root.keyGroups

                        delegate: SettingsGroup {
                            id: keyGroup

                            required property var modelData
                            readonly property Repeater rowRepeater: keyRepeater

                            objectName: "keymapGroup"
                            visible: !root.searching
                            title: modelData.title
                            titleLabel.objectName: "keymapCategory"

                            Repeater {
                                id: keyRepeater

                                model: keyGroup.modelData.rows
                                onItemAdded: ++keysPage.rowsMade
                                onItemRemoved: ++keysPage.rowsMade

                                delegate: SettingRow {
                                    id: keyRow

                                    required property var modelData
                                    required property int index
                                    readonly property real chipMinimum: {
                                        let widest = 0;
                                        for (let at = 0; at < chips.count; ++at) {
                                            const chip = chips.itemAt(at);
                                            widest = Math.max(widest, chip ? chip.implicitWidth : 0);
                                        }
                                        return widest;
                                    }
                                    // The keys of the row on one line.
                                    readonly property real chipsWidth: {
                                        let total = 0;
                                        for (let at = 0; at < chips.count; ++at) {
                                            const chip = chips.itemAt(at);
                                            total += (chip ? chip.implicitWidth : 0) + (at > 0 ? keysFlow.spacing : 0);
                                        }
                                        return total;
                                    }
                                    // What the row has apart from the keys column: the
                                    // text as the row asks for it (textNeed, not only
                                    // textMinimum), or the row goes narrow.
                                    readonly property real fixedWidth: keyRow.chrome - keyRow.textMinimum + keyRow.textNeed + 2 + controlBoxSpacing + addButton.implicitWidth
                                    readonly property real controlBoxSpacing: Roost.theme.space
                                    // The heading of the category, which revealFocused
                                    // brings into view with the first row of it.
                                    readonly property Item headingLabel: index === 0 ? keyGroup.titleLabel : null
                                    // Where the keyboard goes from the search: not the × of a key,
                                    // a second Enter of which would remove it.
                                    readonly property Item resultControl: addButton

                                    // The control that the keyboard goes to for a row after a
                                    // change: the × of the first of `chords` that the row
                                    // has, else "Add key".
                                    function buttonFor(chords) {
                                        for (const chord of chords) {
                                            for (let at = 0; at < chips.count; ++at) {
                                                const chip = chips.itemAt(at);
                                                if (chip !== null && keyChords.sameKey(chip.modelData.text) === keyChords.sameKey(chord)) {
                                                    return chip.removeButton;
                                                }
                                            }
                                        }
                                        return addButton;
                                    }

                                    objectName: "keymapRow"
                                    searchable: false
                                    controlLeast: keysPage.chipMinimum + controlBoxSpacing + addButton.implicitWidth
                                    title: modelData.title
                                    help: modelData.command + (modelData.when ? "  (" + modelData.when + ")" : "")
                                    modified: modelData.changed
                                    resetTip: "Reset to default keys"
                                    // On the line of the first key and of Add key.
                                    resetAlignment: Qt.AlignTop
                                    resetEnabled: !root.keysWriting
                                    resetLabel: "Reset the keys of " + modelData.title
                                    titleName: "keymapTitle"
                                    helpName: "keymapCommand"
                                    modifiedName: "keymapChanged"
                                    slotName: "resetKeysSlot"
                                    resetName: "resetKeysButton"
                                    onReset: root.resetKeys(modelData)
                                    // The line with Undo of the reset of this row.
                                    footer: Loader {
                                        Layout.fillWidth: true
                                        active: root.isUndoRow(keyRow.modelData)
                                        visible: active
                                        sourceComponent: keysUndoLine
                                    }

                                    Flow {
                                        id: keysFlow

                                        // Fills, between its least and its greatest: a
                                        // layout takes the preferred width of what does not
                                        // fill as its least, and the least width of the
                                        // window would follow the width of the page.
                                        Layout.fillWidth: true
                                        Layout.minimumWidth: keysPage.chipMinimum
                                        Layout.preferredWidth: keysPage.keysWidth
                                        Layout.maximumWidth: keysPage.keysWidth
                                        Layout.alignment: Qt.AlignTop
                                        spacing: Roost.theme.space

                                        Repeater {
                                            id: chips

                                            model: keyRow.modelData.keys

                                            delegate: RowLayout {
                                                id: keyChip

                                                required property var modelData
                                                readonly property Item removeButton: removeKeyButton

                                                spacing: Roost.theme.spaceSmall

                                                // The key in a keycap for each of its keys, "+"
                                                // between them. It is one thing to a reader of the
                                                // screen: the text of the whole key.
                                                Row {
                                                    id: keyCaps

                                                    objectName: "keymapKey"
                                                    readonly property string text: keyChip.modelData.text

                                                    spacing: Roost.theme.spaceSmall
                                                    Accessible.role: Accessible.StaticText
                                                    Accessible.name: keyCaps.text

                                                    Repeater {
                                                        model: keyChords.parts(keyCaps.text)

                                                        delegate: Row {
                                                            id: capPart

                                                            required property int index
                                                            required property string modelData

                                                            spacing: Roost.theme.spaceSmall

                                                            Label {
                                                                objectName: "keymapPlus"
                                                                anchors.verticalCenter: keycap.verticalCenter
                                                                visible: capPart.index > 0
                                                                color: Roost.theme.textMuted
                                                                text: "+"
                                                                Accessible.ignored: true
                                                            }

                                                            Rectangle {
                                                                id: keycap

                                                                objectName: "keycap"
                                                                readonly property string text: capPart.modelData

                                                                implicitWidth: Math.max(capText.implicitWidth + 12, implicitHeight)
                                                                implicitHeight: capText.implicitHeight + 6
                                                                width: implicitWidth
                                                                height: implicitHeight
                                                                radius: Roost.theme.radiusSmall
                                                                color: Roost.theme.controlBackground
                                                                border.width: 1
                                                                border.color: Roost.theme.line

                                                                Label {
                                                                    id: capText

                                                                    anchors.centerIn: parent
                                                                    text: keycap.text
                                                                    Accessible.ignored: true
                                                                }
                                                            }
                                                        }
                                                    }
                                                }

                                                FormButton {
                                                    id: removeKeyButton

                                                    objectName: "removeKeyButton"
                                                    implicitWidth: Roost.theme.iconButtonSize
                                                    minHeight: Roost.theme.iconButtonSize
                                                    leftPadding: 0
                                                    rightPadding: 0
                                                    text: "\u00d7"
                                                    enabled: !root.keysWriting
                                                    Accessible.name: "Remove " + keyChip.modelData.text + " from " + keyRow.modelData.title
                                                    onClicked: root.removeKey(keyRow.modelData, keyChip.modelData.text)
                                                }
                                            }
                                        }

                                        // A key of the plugins that another entry holds:
                                        // Reset of this row does not give it back.
                                        Repeater {
                                            model: keyRow.modelData.held

                                            delegate: Label {
                                                required property var modelData

                                                objectName: "keymapHeld"
                                                // Wraps inside the column, and asks for no
                                                // width of it (the column's least is a chip).
                                                width: Math.min(implicitWidth, keysFlow.width)
                                                wrapMode: Text.Wrap
                                                color: Roost.theme.textMuted
                                                font: Roost.theme.metaFont
                                                text: modelData.key + " is held by " + root.titleOf(modelData.command)
                                            }
                                        }

                                        // A key of the row that a key of a panel type
                                        // has too: in that panel the other command runs.
                                        Repeater {
                                            model: keyRow.modelData.shadowed

                                            delegate: Label {
                                                required property var modelData

                                                objectName: "keymapShadowed"
                                                width: Math.min(implicitWidth, keysFlow.width)
                                                wrapMode: Text.Wrap
                                                color: Roost.theme.warning
                                                font: Roost.theme.metaFont
                                                text: modelData.key + " is shadowed in " + modelData.when + " by " + root.titleOf(modelData.command)
                                            }
                                        }
                                    }

                                    // Tabler Icons' plus.
                                    IconButton {
                                        id: addButton

                                        objectName: "addKeyButton"
                                        Layout.alignment: Qt.AlignTop
                                        Layout.minimumWidth: implicitWidth
                                        paths: '<path d="M12 5l0 14" /><path d="M5 12l14 0" />'
                                        tip: "Add key"
                                        enabled: !root.keysWriting
                                        Accessible.name: "Add a key to " + keyRow.modelData.title
                                        onClicked: root.addKey(keyRow.modelData)
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
    }
}
