import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Templates as T
import Roost.Api

// The bar of the session under the input of the chat (ChatPanel.qml,
// 18-style.md): the permission mode (shown only), the model with its effort,
// the running work (ChatWork), the context and the plan limits; the model, the
// context and the limits are buttons that open their cards. What `status` does
// not say has no item: an agent that lists no `models` has its model shown as
// text.
//
// A card goes up from the bar, does not dim the chat, and closes by Escape or a
// press outside; the keyboard goes back to where it was when the card opened,
// and to the input (`focusReturned`) when that is gone.
RowLayout {
    id: root

    objectName: "chatFooter"

    // The ChatModel of the session, or null.
    property var chat: null

    readonly property string modeName: chat !== null ? chat.modeName : ""
    readonly property string modelName: chat !== null ? chat.modelName : ""
    readonly property string effortName: chat !== null ? root.effortLabel(chat.effort) : ""
    readonly property var context: chat !== null && chat.context.usedPercentage !== undefined ? chat.context : null
    readonly property int contextPercent: context !== null ? context.usedPercentage : -1
    // The plan limits of the account, [{name, short, used, resetsAt}].
    readonly property var limits: {
        const windows = chat !== null ? chat.limits : ({});
        return [["fiveHour", "5-hour limit", "5h"], ["sevenDay", "Weekly limit", "7d"]].filter(one => windows[one[0]] !== undefined).map(one => ({
                    name: one[1],
                    short: one[2],
                    used: Math.floor(windows[one[0]].usedPercentage),
                    resetsAt: windows[one[0]].resetsAt
                }));
    }
    // The limit in the bar: the 5-hour one, or the fullest one near its end.
    readonly property var limit: {
        const near = limits.filter(one => one.used >= root.nearPercent).sort((a, b) => b.used - a.used);
        return near.length > 0 ? near[0] : limits.length > 0 ? limits[0] : null;
    }
    // What the model card offers, and what keeps it from being chosen now.
    readonly property var models: chat !== null ? chat.models : []
    readonly property var efforts: chat !== null ? chat.efforts : []
    readonly property bool choosable: models.length > 0
    readonly property var switching: chat !== null ? chat.switching : ({})
    property bool dialogOpen: false
    // Whether the chat has an input that can take /compact.
    property bool compactable: true
    // What the context is made of; an agent that cannot tell has no `state`.
    readonly property var categories: chat !== null ? chat.categories : ({})
    readonly property bool categoriesKnown: categories.state !== undefined
    readonly property var categoryRows: categories.rows ?? []
    readonly property bool readingCategories: categories.state === "pending"
    // Why the categories cannot be read now; empty when they can.
    readonly property string categoriesLock: working ? "Claude is working. Read the categories when it is done." : dialogOpen ? "Answer the dialog first." : switchGoes ? "Wait for the change of the model to finish." : ""
    readonly property string categoriesError: "Could not read the categories. Open the terminal to see /context."
    // Why the command that reads them was refused; set by the panel.
    property string categoriesRefusal: ""
    readonly property bool contextShown: contextPopup.visible
    // The chat whose read was seen to go: only its end is said.
    property var readingOf: null
    // The number of the last answer when that read began.
    property var readingCount
    readonly property bool switchGoes: switching.state === "pending" || switching.state === "waiting"
    readonly property bool effortLocked: switchGoes || dialogOpen || readingCategories
    // The backend refuses a model to a session that works.
    readonly property bool working: chat !== null && chat.state === "working"
    readonly property bool modelLocked: effortLocked || working
    // "Opus 5.6" is the alias "opus" and the version "5.6".
    readonly property string modelAlias: modelName.split(" ")[0].toLowerCase()
    readonly property bool shownAny: modeName !== "" || modelName !== "" || work.shown.length > 0 || context !== null || limit !== null
    // From here the context and a limit are said to be near their end.
    readonly property int nearPercent: 80
    // Where the time to a reset is counted from, ms since the epoch; a test
    // sets its own.
    property var clock: () => Date.now()
    property double nowMs: 0

    signal callRequested(string id)
    signal subagentRequested(string id, string title)
    // Where ChatWork shows the running subagents; no room: in the bar.
    property alias side: work.side
    property alias sideRoom: work.sideRoom
    signal compactRequested
    signal terminalRequested
    // What had the keyboard when a card opened is gone.
    signal focusReturned

    spacing: gap(level)
    onVisibleChanged: if (!visible) {
        modelPopup.close();
        contextPopup.close();
        usagePopup.close();
    }
    onChoosableChanged: if (!choosable)
        modelPopup.close()
    onModelNameChanged: if (modelName === "")
        modelPopup.close()
    onModelLockedChanged: Qt.callLater(modelPopup.keepFocus)
    onEffortLockedChanged: Qt.callLater(modelPopup.keepFocus)
    onModelsChanged: Qt.callLater(modelPopup.keepFocus)
    onEffortsChanged: Qt.callLater(modelPopup.keepFocus)
    onSwitchingChanged: Qt.callLater(modelPopup.keepFocus)
    onContextChanged: if (context === null)
        contextPopup.close()
    onCategoriesLockChanged: Qt.callLater(contextPopup.keepFocus)
    onCategoriesKnownChanged: Qt.callLater(contextPopup.keepFocus)
    onCategoriesChanged: {
        if (readingOf === chat && categories.state === "failed") {
            Accessible.announce(categoriesError, Accessible.Assertive);
        } else if (readingOf === chat && categories.state === "idle" && categories.count !== undefined && categories.count !== readingCount) {
            // Idle with no new answer is a read that was dropped.
            Accessible.announce("Categories updated");
        }
        // The answer may be counted before the read ends.
        if (readingOf !== chat) {
            readingCount = categories.count;
        }
        // Not readingCategories: its binding may not have run yet.
        readingOf = categories.state === "pending" ? chat : null;
    }
    onLimitChanged: if (limit === null)
        usagePopup.close()

    // Whether the card `name` ("model", "effort", "context" or "usage") has
    // what to show now.
    function canOpen(name) {
        switch (name) {
        case "context":
            return visible && context !== null;
        case "usage":
            return visible && limit !== null;
        default:
            return visible && choosable && modelName !== "" && (name === "model" || efforts.length > 0);
        }
    }

    // Opens the card `name` for a command, typed or run from the palette or
    // the menu; false when there is no such card now. "effort" is the card of
    // the model with the keyboard on the levels.
    function openCard(name) {
        if (!canOpen(name)) {
            return false;
        }
        const card = name === "context" ? contextPopup : name === "usage" ? usagePopup : modelPopup;
        card.commanded = true;
        modelPopup.toEffort = name === "effort";
        card.open();
        return true;
    }

    function effortLabel(level) {
        return ({
                low: "Low",
                medium: "Medium",
                high: "High",
                xhigh: "xHigh",
                max: "Max",
                auto: "Auto"
            })[level] ?? level;
    }

    // A button of the bar that is hidden with the keyboard on it gives it to
    // the button of the work that took its place, or to the input. Called
    // later: by then the replacement is shown.
    function keepKeyboard() {
        const item = root.Window.activeFocusItem;
        // Not when the whole panel is hidden: its keyboard is not to be moved.
        if (item === null || item.barKind === undefined || item.visible || !root.parent.visible) {
            return;
        }
        // The button may be of the bar of another chat in the window.
        let owner = item.parent;
        while (owner !== null && owner !== root) {
            owner = owner.parent;
        }
        if (owner === null) {
            return;
        }
        const next = item.barKind === "work" ? work.shownButton() : null;
        if (next !== null) {
            next.forceActiveFocus(Qt.TabFocusReason);
        } else {
            root.focusReturned();
        }
    }

    function tokens(count) {
        return count >= 1000000 ? Math.round(count / 100000) / 10 + "M" : count >= 1000 ? Math.round(count / 1000) + "k" : String(count);
    }

    // "6d 14h", "3h 9m", "12m".
    function until(seconds) {
        const left = Math.max(60, seconds - Math.floor(nowMs / 1000));
        const days = Math.floor(left / 86400);
        const hours = Math.floor(left % 86400 / 3600);
        const minutes = Math.floor(left % 3600 / 60);
        return days > 0 ? days + "d " + hours + "h" : hours > 0 ? hours + "h " + minutes + "m" : minutes + "m";
    }

    function tintOf(percent) {
        return percent >= 95 ? Roost.theme.error : percent >= root.nearPercent ? Roost.theme.warning : Roost.theme.textSecondary;
    }

    // What gives way in a narrow panel, one step after another: 1 the word of
    // the mode, 2 the effort, 3 the words of the work, 4 the number of the
    // limit (kept near its end), the icon of the model and half of the
    // paddings, 5 the number of the context (kept near its end) and a button
    // for each kind of work. The name of the model is not cut while anything
    // else can go.
    readonly property int fitting: {
        for (let step = 0; step < 5; ++step) {
            if (widthAt(step) <= width) {
                return step;
            }
        }
        return 5;
    }
    // Taken after the layout: a step taken while it arranges changes the words
    // of the buttons, and the layout does not place them anew.
    property int level: 0
    onFittingChanged: Qt.callLater(root.takeStep)
    Component.onCompleted: takeStep()

    function takeStep() {
        level = fitting;
    }

    function pad(step) {
        return step < 4 ? Roost.theme.space : Roost.theme.spaceSmall;
    }

    // Between the items; at the last step the paddings of the buttons are
    // enough.
    function gap(step) {
        return step < 5 ? Roost.theme.spaceSmall : 0;
    }

    // The room at the sides of the mode and of the model (the model keeps it
    // on the left).
    function margin(step) {
        return step < 4 ? Roost.theme.spaceSmall : 0;
    }

    function aliasName(alias) {
        return alias.charAt(0).toUpperCase() + alias.slice(1);
    }

    function modelText(step) {
        if (switching.state === "pending") {
            return "Switching to " + (switching.kind === "effort" ? effortLabel(switching.to) : aliasName(switching.to)) + "…";
        }
        if (switching.state === "waiting") {
            return "Waiting in terminal";
        }
        return step < 2 && effortName !== "" ? modelName + " · " + effortName : modelName;
    }

    function contextText(step) {
        return contextPercent < 0 || step >= 5 && contextPercent < nearPercent ? "" : contextPercent + "%";
    }

    function limitText(step) {
        return limit === null || step >= 4 && limit.used < nearPercent ? "" : limit.short + " " + limit.used + "%";
    }

    function contextIcons(step) {
        return contextPercent >= nearPercent && step < 4 ? 2 : 1;
    }

    function widthAt(step) {
        const text = value => value === "" ? 0 : Math.ceil(metrics.advanceWidth(value)) + Roost.theme.spaceSmall;
        const button = icons => Math.max(24, 2 * pad(step) + icons * iconSize + (icons - 1) * Roost.theme.spaceSmall);
        let sum = 0;
        if (modeName !== "") {
            sum += iconSize + 2 * margin(step) + (step < 1 ? text(modeName) : 0) + gap(step);
        }
        if (modelName !== "") {
            const icon = step < 4 ? iconSize : -Roost.theme.spaceSmall;
            const sides = choosable ? 2 * pad(step) + iconSize + Roost.theme.spaceSmall : Roost.theme.spaceSmall + margin(step);
            sum += icon + text(modelText(step)) + sides + gap(step);
        }
        // The work, a RowLayout with a spacer before its buttons.
        const group = words => 2 * Roost.theme.space + iconSize + text(words);
        const word = (running, noun) => work.words(running, noun, step >= 3);
        if (work.shown.length > 0 && step >= 5) {
            sum += group(String(work.shown.length));
        } else {
            if (work.agents > 0) {
                sum += group(step >= 3 ? String(work.agents) : work.plural(work.agents, "agent"));
            }
            const shells = work.shells + work.shellsEnded;
            const monitors = work.monitors + work.monitorsEnded;
            if (shells + monitors > 0) {
                sum += group(shells > 0 ? word(work.shells, "shell") : word(work.monitors, "monitor"));
                if (shells > 0 && monitors > 0) {
                    sum += iconSize + text(word(work.monitors, "monitor")) + text("·") + 3 * Roost.theme.spaceSmall;
                }
            }
        }
        sum += gap(step);
        if (context !== null) {
            sum += button(contextIcons(step)) + text(contextText(step)) + gap(step);
        }
        if (limit !== null) {
            sum += button(1) + text(limitText(step)) + gap(step);
        }
        return sum;
    }

    // The time of `seconds` of the epoch, with the date when it is not today's.
    function timeOf(seconds) {
        const when = new Date(seconds * 1000);
        return Qt.formatDateTime(when, when.toDateString() === new Date(nowMs).toDateString() ? "HH:mm" : "d MMM HH:mm");
    }

    readonly property real iconSize: Math.round(14 * Roost.theme.fontScale)

    FontMetrics {
        id: metrics

        font: Roost.theme.withWeight(Roost.theme.metaFont, Roost.theme.metaFont.weight, true)
    }

    Timer {
        interval: 10000
        repeat: true
        running: usagePopup.visible || contextPopup.visible
        onTriggered: root.nowMs = root.clock()
    }

    // Tabler Icons: alert-triangle, clock-hour-4, cpu (THIRD_PARTY_LICENSES).
    readonly property string alertPaths: '<path d="M12 9v4"/><path d="M10.363 3.591l-8.106 13.534a1.914 1.914 0 0 0 1.636 2.871h16.214a1.914 1.914 0 0 0 1.636 -2.87l-8.106 -13.536a1.914 1.914 0 0 0 -3.274 0z"/><path d="M12 16h.01"/>'
    readonly property string clockPaths: '<path d="M3 12a9 9 0 1 0 18 0a9 9 0 1 0 -18 0"/><path d="M12 12l3 2"/><path d="M12 7v5"/>'
    readonly property string cpuPaths: '<path d="M5 6a1 1 0 0 1 1 -1h12a1 1 0 0 1 1 1v12a1 1 0 0 1 -1 1h-12a1 1 0 0 1 -1 -1z"/><path d="M9 9h6v6h-6z"/><path d="M3 10h2"/><path d="M3 14h2"/><path d="M10 3v2"/><path d="M14 3v2"/><path d="M21 10h-2"/><path d="M21 14h-2"/><path d="M14 21v-2"/><path d="M10 21v-2"/>'
    // A picture for each mode, so that the word can go in a narrow panel; a
    // shield for the rest. Tabler Icons: pencil, list-check, bolt, shield.
    readonly property var modePaths: ({
            acceptEdits: '<path d="M4 20h4l10.5 -10.5a2.828 2.828 0 1 0 -4 -4l-10.5 10.5v4"/><path d="M13.5 6.5l4 4"/>',
            plan: '<path d="M3.5 5.5l1.5 1.5l2.5 -2.5"/><path d="M3.5 11.5l1.5 1.5l2.5 -2.5"/><path d="M3.5 17.5l1.5 1.5l2.5 -2.5"/><path d="M11 6l9 0"/><path d="M11 12l9 0"/><path d="M11 18l9 0"/>',
            auto: '<path d="M13 3l0 7l6 0l-8 11l0 -7l-6 0l8 -11"/>',
            bypassPermissions: alertPaths
        })

    // The ring of the context: an arc of `percent` over a track.
    component Ring: Item {
        id: ring

        property int percent: 0
        property color tint: Roost.theme.textSecondary

        implicitWidth: root.iconSize
        implicitHeight: root.iconSize

        Icon {
            anchors.fill: parent
            size: root.iconSize
            color: ring.percent > 0 ? Roost.theme.line : Roost.theme.controlBorder
            paths: '<circle cx="12" cy="12" r="9" stroke-width="4"/>'
        }

        Icon {
            anchors.fill: parent
            visible: ring.percent > 0
            size: root.iconSize
            color: ring.tint
            // 56.55 is the length of the circle of radius 9.
            paths: '<circle cx="12" cy="12" r="9" stroke-width="4" stroke-linecap="butt" transform="rotate(-90 12 12)" stroke-dasharray="' + (Math.max(0, Math.min(100, ring.percent)) * 0.5655).toFixed(2) + ' 60"/>'
        }
    }

    component BarButton: RoostButton {
        id: control

        property string paths: ""
        // The percentage of a ring; -1 is no ring.
        property int ring: -1
        property string words: ""
        property string wordsName: ""
        property color ink: control.hovered ? Roost.theme.text : Roost.theme.textSecondary
        // The words may be cut; a chevron says that a card of choices opens.
        property bool cuts: false
        property bool chevron: false
        readonly property string barKind: "card"

        onVisibleChanged: Qt.callLater(root.keepKeyboard)
        // A card that closes may give the keyboard to a button already hidden.
        onActiveFocusChanged: Qt.callLater(root.keepKeyboard)
        variant: "quiet"
        minHeight: Roost.theme.iconButtonSize
        minWidth: 24
        leftPadding: root.pad(root.level)
        rightPadding: root.pad(root.level)
        focusPolicy: Qt.TabFocus
        font: metrics.font

        contentItem: RowLayout {
            spacing: Roost.theme.spaceSmall

            Icon {
                visible: control.paths !== ""
                size: root.iconSize
                color: control.ink
                paths: control.paths
            }

            Ring {
                visible: control.ring >= 0
                percent: control.ring
                tint: control.ink
            }

            Text {
                objectName: control.wordsName
                visible: control.words !== ""
                Layout.fillWidth: true
                Layout.minimumWidth: control.cuts ? 0 : implicitWidth
                text: control.words
                textFormat: Text.PlainText
                elide: control.cuts ? Text.ElideRight : Text.ElideNone
                font: control.font
                color: control.ink
            }

            Icon {
                visible: control.chevron
                size: root.iconSize
                color: control.ink
                // Tabler Icons: chevron-down.
                paths: '<path d="M6 9l6 6l6 -6"/>'
            }
        }
    }

    // A card over the bar; its right edge is the one of the bar.
    component Card: Popup {
        id: card

        // Where the keyboard goes when the card opens.
        property Item first: null
        property Item opener: null
        // Read before the card takes the keyboard from the opener.
        property bool byKeyboard: false
        // Opened by a command (openCard), which is typed or chosen by keys.
        property bool commanded: false
        property real room: 0
        // The card goes up from the left edge of the bar, not the right one.
        property bool leftSide: false
        default property alias content: body.data
        // Room for the ring of a focused button inside the clipped view.
        readonly property real ringRoom: 2 + Roost.theme.cursorRingWidth

        function fit() {
            room = root.mapToItem(null, 0, 0).y - Roost.theme.spaceSmall - Roost.theme.space;
        }

        // The control that has the keyboard is not left beyond the edge of a
        // card that was cut.
        function reveal() {
            let item = root.Window.activeFocusItem;
            while (item !== null && item !== body) {
                item = item.parent;
            }
            const target = item !== null ? root.Window.activeFocusItem : first;
            if (target !== null) {
                const top = target.mapToItem(view.contentItem, 0, 0).y - ringRoom;
                const bottom = top + target.height + 2 * ringRoom;
                view.contentY = Math.max(Math.min(view.contentY, top), bottom - view.height);
            }
        }

        parent: root
        width: Math.min(Math.round(320 * Math.max(1, Roost.theme.fontScale)), root.width)
        height: Math.min(implicitHeight, room)
        x: leftSide ? 0 : root.width - width
        y: -height - Roost.theme.spaceSmall
        padding: Roost.theme.panelGap - ringRoom
        focus: true
        // Modal so that a press outside closes and does not act on what lies
        // under it; the chat is not dimmed.
        modal: true
        dim: false
        closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
        onAboutToShow: {
            opener = root.Window.activeFocusItem;
            byKeyboard = commanded || opener !== null && opener.visualFocus === true;
            root.nowMs = root.clock();
            fit();
        }
        onOpened: {
            // The ring shows when the card was opened with the keyboard.
            (first ?? view).forceActiveFocus(byKeyboard ? Qt.TabFocusReason : Qt.PopupFocusReason);
            reveal();
        }
        onClosed: {
            commanded = false;
            if (opener !== null && opener.visible && opener.enabled) {
                opener.forceActiveFocus(Qt.TabFocusReason);
            } else {
                root.focusReturned();
            }
        }

        // The layout places the button after the card is shown.
        property Connections placed: Connections {
            target: card.first

            function onYChanged() {
                card.reveal();
            }
        }
        // A property: the default one takes the rows of the card.
        property Connections heights: Connections {
            target: root.Window.window

            function onHeightChanged() {
                if (card.visible) {
                    Qt.callLater(card.fit);
                }
            }

            function onActiveFocusItemChanged() {
                if (card.opened) {
                    card.reveal();
                }
            }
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

        contentItem: Flickable {
            id: view

            implicitHeight: contentHeight
            contentWidth: width
            contentHeight: body.implicitHeight + 2 * card.ringRoom
            clip: true
            boundsBehavior: Flickable.StopAtBounds
            onHeightChanged: card.reveal()
            ScrollBar.vertical: ScrollBar {}
            // The keys scroll a card that does not fit.
            Keys.onUpPressed: contentY = Math.max(0, contentY - Roost.theme.rowHeight)
            Keys.onDownPressed: contentY = Math.max(0, Math.min(contentHeight - height, contentY + Roost.theme.rowHeight))

            ColumnLayout {
                id: body

                x: card.ringRoom
                y: card.ringRoom
                width: view.width - 2 * card.ringRoom
                spacing: Roost.theme.panelGap
            }
        }
    }

    component Title: Text {
        Layout.fillWidth: true
        font: Roost.theme.groupFont
        color: Roost.theme.textStrong
        elide: Text.ElideRight
        Accessible.role: Accessible.Heading
        Accessible.name: text
    }

    component Note: Text {
        Layout.fillWidth: true
        textFormat: Text.PlainText
        font: Roost.theme.metaFont
        color: Roost.theme.textSecondary
        wrapMode: Text.Wrap
    }

    component Fact: RowLayout {
        id: fact

        property string name
        property string value

        Layout.fillWidth: true
        spacing: Roost.theme.space

        Note {
            text: fact.name
        }

        Text {
            text: fact.value
            font: metrics.font
            color: Roost.theme.text
        }
    }

    // A name with its percentage, the bar of it and a line under.
    component Meter: ColumnLayout {
        id: meter

        property string name
        property string note
        property int percent: 0
        readonly property bool near: percent >= root.nearPercent
        readonly property color tint: near ? root.tintOf(percent) : Roost.theme.text

        Layout.fillWidth: true
        spacing: Roost.theme.spaceSmall
        Accessible.role: Accessible.StaticText
        Accessible.name: name + ", " + percent + "% used" + (near ? ", near the limit. " : ". ") + note

        RowLayout {
            Layout.fillWidth: true
            spacing: Roost.theme.spaceSmall

            Text {
                objectName: "chatMeterName"
                Layout.fillWidth: true
                text: meter.name
                textFormat: Text.PlainText
                wrapMode: Text.Wrap
                font: Roost.theme.rowFont
                color: Roost.theme.text
            }

            Icon {
                objectName: "chatMeterAlert"
                visible: meter.near
                size: root.iconSize
                color: meter.tint
                paths: root.alertPaths
            }

            Text {
                text: meter.percent + "%"
                font: Roost.theme.withWeight(Roost.theme.rowFont, Font.DemiBold, true)
                color: meter.tint
            }
        }

        Rectangle {
            Layout.fillWidth: true
            implicitHeight: 8
            radius: height / 2
            color: Roost.theme.pressedBackground

            Rectangle {
                width: meter.percent > 0 ? Math.max(parent.height, parent.width * Math.min(100, meter.percent) / 100) : 0
                height: parent.height
                radius: height / 2
                color: meter.near ? meter.tint : Roost.theme.accent
            }
        }

        Note {
            objectName: "chatMeterNote"
            text: meter.note
        }
    }

    // A row of the model card.
    component Choice: RoostButton {
        id: choice

        property string label
        property string version: ""
        property bool chosen: false

        objectName: "chatModelChoice" + label
        Layout.fillWidth: true
        variant: "quiet"
        focusPolicy: Qt.TabFocus
        text: label
        Accessible.role: Accessible.RadioButton
        Accessible.name: version !== "" ? label + " " + version : label
        Accessible.checkable: true
        Accessible.checked: chosen
        Keys.onUpPressed: modelPopup.step(choice, -1)
        Keys.onDownPressed: modelPopup.step(choice, 1)

        contentItem: RowLayout {
            spacing: Roost.theme.space

            Item {
                implicitWidth: root.iconSize
                implicitHeight: root.iconSize

                Icon {
                    visible: choice.chosen
                    size: root.iconSize
                    color: Roost.theme.focus
                    // Tabler Icons: check.
                    paths: '<path d="M5 12l5 5l10 -10"/>'
                }
            }

            Text {
                Layout.fillWidth: true
                text: choice.label
                textFormat: Text.PlainText
                elide: Text.ElideRight
                font: choice.font
                color: choice.enabled ? Roost.theme.text : Roost.theme.textMuted
            }

            Text {
                visible: choice.version !== ""
                text: choice.version
                textFormat: Text.PlainText
                font: metrics.font
                color: Roost.theme.textSecondary
            }
        }
    }

    // The mode of permissions: shown, not a button.
    RowLayout {
        id: mode

        readonly property string text: root.modeName
        readonly property color color: {
            switch (root.chat !== null ? root.chat.mode : "") {
            case "plan":
                return Roost.theme.stateWorking;
            case "acceptEdits":
                return Roost.theme.textStrong;
            case "auto":
                return Roost.theme.warning;
            case "bypassPermissions":
                return Roost.theme.error;
            default:
                return Roost.theme.textSecondary;
            }
        }

        objectName: "chatFooterMode"
        visible: root.modeName !== ""
        spacing: Roost.theme.spaceSmall
        Layout.leftMargin: root.margin(root.level)
        Layout.rightMargin: root.margin(root.level)
        Accessible.role: Accessible.StaticText
        Accessible.name: "Permission mode " + text
        ToolTip.visible: modeHover.hovered
        ToolTip.delay: 600
        ToolTip.text: "Permission mode " + text

        HoverHandler {
            id: modeHover
        }

        Icon {
            size: root.iconSize
            color: mode.color
            paths: root.modePaths[root.chat !== null ? root.chat.mode : ""] ?? '<path d="M12 3a12 12 0 0 0 8.5 3a12 12 0 0 1 -8.5 15a12 12 0 0 1 -8.5 -15a12 12 0 0 0 8.5 -3"/>'
        }

        Text {
            objectName: "chatFooterModeText"
            visible: root.level < 1
            text: mode.text
            textFormat: Text.PlainText
            font: metrics.font
            color: mode.color
        }
    }

    // The model and the effort: a button where the agent can switch them, else
    // only text.
    BarButton {
        id: modelButton

        readonly property bool plain: !root.choosable

        objectName: "chatFooterModel"
        visible: root.modelName !== ""
        Layout.fillWidth: true
        Layout.minimumWidth: 0
        Layout.maximumWidth: Math.ceil(implicitWidth)
        minWidth: 0
        leftPadding: plain ? Roost.theme.spaceSmall : root.pad(root.level)
        rightPadding: plain ? root.margin(root.level) : root.pad(root.level)
        focusPolicy: plain ? Qt.NoFocus : Qt.TabFocus
        down: plain ? false : pressed
        paths: root.level >= 4 ? "" : root.switchGoes ? root.clockPaths : root.cpuPaths
        words: root.modelText(root.level)
        wordsName: "chatFooterModelText"
        cuts: true
        chevron: !plain
        ink: !plain && hovered ? Roost.theme.text : Roost.theme.textSecondary
        tip: Accessible.name
        Accessible.role: plain ? Accessible.StaticText : Accessible.Button
        Accessible.name: "Model " + root.modelName + (root.effortName !== "" ? ", effort " + root.effortName : "") + (root.switching.state === "pending" ? ", " + root.modelText(0) : root.switching.state === "waiting" ? ", waiting for an answer in the terminal" : "")
        onClicked: if (!plain)
            modelPopup.open()

        Binding {
            target: modelButton.background
            property: "visible"
            value: !modelButton.plain
        }
    }

    // The running subagents, shells and monitors: counts and a list; Enter on a
    // row opens the chat of the subagent or scrolls the feed to the call.
    ChatWork {
        id: work

        chat: root.chat
        compact: root.level >= 3
        merged: root.level >= 5
        maxWidth: root.width
        // The paddings of its buttons are the gap.
        spacing: 0
        Layout.fillWidth: true
        onCallRequested: id => root.callRequested(id)
        onSubagentRequested: (id, title) => root.subagentRequested(id, title)
        onButtonChanged: Qt.callLater(root.keepKeyboard)
        onKeyboardLost: root.focusReturned()
    }

    BarButton {
        objectName: "chatFooterContext"
        visible: root.context !== null
        paths: root.contextPercent >= root.nearPercent ? root.alertPaths : ""
        // Near the end of a narrow bar the triangle stands for the ring.
        ring: root.contextIcons(root.level) === 1 && root.contextPercent >= root.nearPercent ? -1 : Math.max(0, root.contextPercent)
        words: root.contextText(root.level)
        wordsName: "chatFooterContextText"
        ink: root.contextPercent >= root.nearPercent ? root.tintOf(root.contextPercent) : hovered ? Roost.theme.text : Roost.theme.textSecondary
        tip: "Context"
        Accessible.name: "Context " + root.contextPercent + "% used"
        onClicked: contextPopup.open()
    }

    BarButton {
        readonly property int used: root.limit !== null ? root.limit.used : 0

        objectName: "chatFooterUsage"
        visible: root.limit !== null
        paths: used >= root.nearPercent ? root.alertPaths : root.clockPaths
        words: root.limitText(root.level)
        wordsName: "chatFooterUsageText"
        ink: used >= root.nearPercent ? root.tintOf(used) : hovered ? Roost.theme.text : Roost.theme.textSecondary
        tip: "Plan usage"
        Accessible.name: root.limit !== null ? root.limit.name + " " + used + "% used" : "Plan usage"
        onClicked: usagePopup.open()
    }

    Card {
        id: modelPopup

        objectName: "chatModelPopup"
        leftSide: true

        // The card was asked for the effort.
        property bool toEffort: false

        function rows() {
            const found = [];
            for (let at = 0; at < modelRows.count; ++at) {
                found.push(modelRows.itemAt(at));
            }
            return found;
        }

        function currentEffort() {
            for (let at = 0; at < effortTabs.count; ++at) {
                if (effortTabs.itemAt(at).current) {
                    return effortTabs.itemAt(at);
                }
            }
            return effortTabs.itemAt(0);
        }

        // The answer to a question of the switch, else the row of the current
        // model, else the current level; the level first after `/effort`.
        function start() {
            if (root.switching.state === "waiting") {
                return answerButton;
            }
            if (toEffort && !root.effortLocked) {
                return currentEffort();
            }
            if (!root.modelLocked) {
                return rows().find(row => row.chosen) ?? rows()[0];
            }
            return root.effortLocked ? null : currentEffort();
        }

        // ↑ and ↓ over the rows; below the last one are the levels.
        function step(row, by) {
            const all = rows();
            const next = all[all.indexOf(row) + by] ?? (by > 0 ? currentEffort() : null);
            if (next !== null) {
                next.forceActiveFocus(Qt.TabFocusReason);
            }
        }

        // What had the keyboard is off now.
        function keepFocus() {
            const item = root.Window.activeFocusItem;
            // Not a button that is there and on: the card itself has it. The
            // type of the template: AbstractButton is one of the style, which
            // RoostButton is not.
            if (opened && !(item instanceof T.AbstractButton && item.enabled && item.visible)) {
                (start() ?? contentItem).forceActiveFocus(Qt.TabFocusReason);
            }
        }

        function chooseModel(alias) {
            root.chat.setModel(alias);
            close();
        }

        function chooseEffort(level) {
            root.chat.setEffort(level);
            close();
        }

        onAboutToShow: first = start()
        onClosed: toEffort = false

        ColumnLayout {
            Layout.fillWidth: true
            spacing: 0

            Note {
                objectName: "chatModelBusy"
                visible: root.working && !root.effortLocked
                text: "The model can change when Claude is done."
                Layout.bottomMargin: Roost.theme.spaceSmall
            }

            Note {
                objectName: "chatModelReading"
                visible: root.readingCategories && !root.dialogOpen
                text: "Wait for the categories to be read."
                Layout.bottomMargin: Roost.theme.spaceSmall
            }

            Note {
                visible: root.dialogOpen && !root.switchGoes
                text: "Answer the dialog first."
                Layout.bottomMargin: Roost.theme.spaceSmall
            }

            Repeater {
                id: modelRows

                model: root.models

                Choice {
                    required property string modelData

                    label: root.aliasName(modelData)
                    chosen: modelData === root.modelAlias
                    version: chosen ? root.modelName.slice(root.modelAlias.length + 1) : ""
                    enabled: !root.modelLocked
                    onClicked: modelPopup.chooseModel(modelData)
                }
            }
        }

        ColumnLayout {
            Layout.fillWidth: true
            visible: root.efforts.length > 0
            spacing: Roost.theme.spaceSmall

            Rectangle {
                Layout.fillWidth: true
                implicitHeight: 1
                color: Roost.theme.line
            }

            Note {
                text: "Effort"
            }

            Rectangle {
                Layout.fillWidth: true
                implicitHeight: effortFlow.implicitHeight + 2 * Roost.theme.spaceSmall
                radius: Roost.theme.radiusControl
                color: Roost.theme.canvas

                // Room for the ring of a focused level.
                Flow {
                    id: effortFlow

                    x: Roost.theme.spaceSmall
                    y: Roost.theme.spaceSmall
                    width: parent.width - 2 * Roost.theme.spaceSmall
                    spacing: Roost.theme.spaceSmall

                    Repeater {
                        id: effortTabs

                        model: root.efforts

                        RoostTab {
                            id: level

                            required property string modelData
                            required property int index

                            function go(by) {
                                const next = effortTabs.itemAt(index + by);
                                if (next !== null) {
                                    next.forceActiveFocus(Qt.TabFocusReason);
                                }
                            }

                            objectName: "chatEffort_" + modelData
                            label: root.effortLabel(modelData)
                            current: root.chat !== null && root.chat.effort === modelData
                            enabled: !root.effortLocked
                            focusPolicy: Qt.TabFocus
                            // The six of them in a row of the card.
                            horizontalPadding: Roost.theme.spaceSmall
                            Accessible.role: Accessible.RadioButton
                            Accessible.checkable: true
                            Accessible.checked: current
                            onClicked: modelPopup.chooseEffort(modelData)
                            // A held key clicks once, as in RoostButton.
                            Keys.onReturnPressed: event => {
                                if (!event.isAutoRepeat) {
                                    click();
                                }
                            }
                            Keys.onEnterPressed: event => {
                                if (!event.isAutoRepeat) {
                                    click();
                                }
                            }
                            Keys.onLeftPressed: go(-1)
                            Keys.onRightPressed: go(1)
                            Keys.onUpPressed: if (!root.modelLocked)
                                modelRows.itemAt(modelRows.count - 1).forceActiveFocus(Qt.TabFocusReason)
                            // Nothing below: the card is not scrolled away.
                            Keys.onDownPressed: event => event.accepted = true
                        }
                    }
                }
            }
        }

        Note {
            objectName: "chatModelWaiting"
            visible: root.switching.state === "waiting"
            color: Roost.theme.attention
            text: root.switching.text || "A question is waiting in the terminal"
        }

        RoostButton {
            id: answerButton

            objectName: "chatModelAnswer"
            visible: root.switching.state === "waiting"
            text: "Answer in terminal"
            onClicked: {
                modelPopup.opener = null;
                modelPopup.close();
                root.terminalRequested();
            }
        }

        Note {
            objectName: "chatModelNote"
            text: (root.working ? "Effort changes from your next message. " : "") + "New sessions will use your choice too, except Max. After a model change the next reply re-reads the whole conversation."
        }
    }

    Card {
        id: contextPopup

        objectName: "chatContextPopup"
        first: root.compactable ? compactButton : null

        // The button that had the keyboard is off or gone.
        function keepFocus() {
            const item = root.Window.activeFocusItem;
            if (opened && !(item instanceof T.AbstractButton && item.enabled && item.visible)) {
                (first ?? contentItem).forceActiveFocus(Qt.TabFocusReason);
            }
        }

        Title {
            text: "Context"
        }

        Meter {
            name: root.context !== null ? root.tokens(root.context.tokens) + " of " + root.tokens(root.context.compactWindow) + " tokens" : ""
            percent: Math.max(0, root.contextPercent)
            note: near ? "Claude Code compacts the conversation soon." : "Claude Code compacts the conversation at 100%."
        }

        ColumnLayout {
            Layout.fillWidth: true
            spacing: Roost.theme.spaceSmall

            Fact {
                name: "Read from cache"
                value: root.context !== null ? root.tokens(root.context.cacheRead) : ""
            }

            Fact {
                name: "Model window"
                value: root.context !== null ? root.tokens(root.context.window) : ""
            }
        }

        ColumnLayout {
            Layout.fillWidth: true
            visible: root.categoriesKnown && root.categoryRows.length > 0
            spacing: Roost.theme.spaceSmall

            Rectangle {
                Layout.fillWidth: true
                implicitHeight: 1
                color: Roost.theme.line
            }

            Note {
                objectName: "chatContextEstimated"
                text: "By category" + (root.categories.at > 0 ? ", estimated at " + root.timeOf(root.categories.at) : "")
            }

            Repeater {
                model: root.categoryRows

                Fact {
                    required property var modelData

                    name: modelData.name
                    value: modelData.tokens
                }
            }
        }

        Note {
            objectName: "chatContextCategoriesError"
            visible: root.categories.state === "failed" && root.categoriesRefusal === ""
            color: Roost.theme.error
            // No line break after the slash of the command.
            text: root.categoriesError.replace("/", "/\u2060")
        }

        Note {
            objectName: "chatContextCategoriesRefusal"
            visible: root.categoriesRefusal !== ""
            color: Roost.theme.error
            text: root.categoriesRefusal
        }

        Note {
            objectName: "chatContextCategoriesNote"
            visible: root.categoriesKnown && !root.readingCategories
            text: root.categoriesLock !== "" ? root.categoriesLock : "Claude gets the answer of /\u2060context with your next message, about 1k tokens."
        }

        // Wraps in a narrow card.
        Flow {
            Layout.fillWidth: true
            spacing: Roost.theme.space
            // The buttons stay at the same place in the row, so it is the row
            // that says where they are now: the list above it came, or the
            // layout placed it.
            onYChanged: contextPopup.reveal()

            RoostButton {
                id: categoriesButton

                objectName: "chatContextCategories"
                visible: root.categoriesKnown
                // On while it reads, so that it keeps the keyboard.
                enabled: root.readingCategories || root.categoriesLock === ""
                text: root.readingCategories ? "Reading Categories…" : root.categoryRows.length > 0 ? "Update Categories" : "Show Categories"
                onClicked: if (!root.readingCategories)
                    root.chat.readContext()
            }

            RoostButton {
                id: compactButton

                objectName: "chatContextCompact"
                visible: root.compactable
                text: "Compact…"
                onClicked: {
                    // The input takes the keyboard, not the button of the card.
                    contextPopup.opener = null;
                    contextPopup.close();
                    root.compactRequested();
                }
            }
        }
    }

    Card {
        id: usagePopup

        objectName: "chatUsagePopup"

        Title {
            text: "Plan usage"
        }

        Repeater {
            model: root.limits

            Meter {
                required property var modelData

                name: modelData.name
                percent: modelData.used
                note: "Resets in " + root.until(modelData.resetsAt)
            }
        }

        Note {
            text: "Shared by all sessions of your account."
        }
    }
}
