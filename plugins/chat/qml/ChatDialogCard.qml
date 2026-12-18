import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Roost.Api

// The card of a dialog of the session at the end of the feed of the chat
// (ChatPanel.qml; 07-agent-adapters.md, "Диалоги в чате"): a permission request
// of a tool (its command or path, a diff as the tool card shows it), the
// questions of AskUserQuestion with their options, or the plan of ExitPlanMode.
// `dialog` is `ChatModel.dialog`; a card with no `kind` is not shown.
//
// The card only tells the person's choice in `answered(dialog, answer)`, as the backend
// takes it (claude.chat.answer): {choice: allow | allowAlways | deny, message?},
// {choice: submit, answers: {<question>: <text>}} or {choice: approve |
// keepPlanning, message?}. Nothing is chosen by default and no key is bound to
// Allow: Enter works on the button that has the focus, and the card takes the
// focus itself, not a button, when the panel had the keyboard.
FocusScope {
    id: root

    objectName: "chatDialogCard"

    // ChatModel.dialog: {id, kind, tool, summary, description, plan,
    // suggestions, questions, diffs}.
    property var dialog: ({})
    // The diff of the request as the rows of the tool card: [{kind, text}].
    property var rows: []
    // The colour of a row of a diff by its kind.
    property var colorOf: kind => Roost.theme.text
    // The answer is on its way, or was refused: the text of the refusal.
    property bool busy: false
    property string error: ""
    // The most lines of the command and of the plan in view at once; the rest
    // scrolls inside the card, nothing is cut or elided: Allow allows all of it.
    readonly property int maxLines: 24

    readonly property string dialogId: dialog.id ?? ""
    readonly property string kind: dialog.kind ?? ""
    readonly property var questions: dialog.questions ?? []
    readonly property var suggestions: dialog.suggestions ?? []
    // By question: the labels picked, the text of Other, whether Other is on.
    property var picked: ({})
    property var otherText: ({})
    property var otherOn: ({})
    // Two questions or more: one tab each, `shown` is the one in view.
    readonly property bool tabbed: kind === "question" && questions.length > 1
    property int shown: 0

    // The tab of `index` takes the view, and the keyboard when `focusTab` or
    // when the keyboard is on the strip already. The keyboard goes first: the
    // tab that has it cannot stop being a stop of Tab.
    function showTab(index, focusTab) {
        const target = Math.max(0, Math.min(questions.length - 1, index));
        let onStrip = focusTab;
        for (let i = 0; i < questions.length; ++i) {
            onStrip = onStrip || tabRepeater.itemAt(i).activeFocus;
        }
        if (onStrip) {
            tabRepeater.itemAt(target).forceActiveFocus(Qt.TabFocusReason);
        }
        shown = target;
    }

    // After a pick of a single select: the next question with no answer, after
    // `index` and round; the keyboard, if it was in the card, goes to its
    // first option.
    function advanceFrom(index) {
        for (let step = 1; step < questions.length; ++step) {
            const next = (index + step) % questions.length;
            if (answerOf(next) === "") {
                const keyboard = root.activeFocus;
                shown = next;
                if (keyboard) {
                    questionRepeater.itemAt(next).focusFirst();
                }
                const header = questions[next].header ?? "";
                Accessible.announce((header !== "" ? header + ": " : "") + questions[next].question, Accessible.Polite);
                return;
            }
        }
    }

    // A card that swaps to another dialog under the mouse can take a click aimed
    // at the old one: the buttons stay off this long after a swap (as a browser
    // keeps a permission prompt off for a moment).
    property int swapGuardMs: 500
    property bool guarded: false
    property string shownId: ""

    // `dialog` is the id the card showed when the person chose.
    signal answered(string dialog, var answer)

    visible: kind !== ""
    activeFocusOnTab: true
    implicitHeight: visible ? card.height : 0

    // The focus of the card when it has the keyboard and no button has it. A
    // card that a button had the focus in must not bring the keyboard back to
    // that button for the next dialog: Enter would allow what was not read.
    Item {
        id: keyboardRest

        focus: true
    }

    onDialogIdChanged: {
        keyboardRest.focus = true;
        picked = {};
        otherText = {};
        otherOn = {};
        shown = 0;
        message.text = "";
        guarded = shownId !== "" && dialogId !== "";
        shownId = dialogId;
        if (guarded) {
            guardTimer.restart();
        }
    }

    Timer {
        id: guardTimer

        interval: root.swapGuardMs
        onTriggered: root.guarded = false
    }

    // What the person chose for question `index`, as the text of the answer.
    function answerOf(index) {
        const labels = (picked[index] ?? []).slice();
        const other = (otherText[index] ?? "").trim();
        if (otherOn[index] === true && other !== "") {
            labels.push(other);
        }
        return labels.join(", ");
    }

    readonly property bool complete: {
        for (let i = 0; i < questions.length; ++i) {
            if (answerOf(i) === "") {
                return false;
            }
        }
        return questions.length > 0;
    }

    function pick(index, label, on) {
        const next = Object.assign({}, picked);
        const was = (next[index] ?? []).filter(one => one !== label);
        if (questions[index].multiSelect) {
            next[index] = on ? was.concat([label]) : was;
        } else {
            next[index] = on ? [label] : [];
            const off = Object.assign({}, otherOn);
            off[index] = false;
            otherOn = off;
        }
        picked = next;
        if (tabbed && on && !questions[index].multiSelect) {
            advanceFrom(index);
        }
    }

    function setOther(index, on) {
        const next = Object.assign({}, otherOn);
        next[index] = on;
        otherOn = next;
        if (on && !questions[index].multiSelect) {
            const cleared = Object.assign({}, picked);
            cleared[index] = [];
            picked = cleared;
        }
    }

    function choose(choice) {
        if (busy || guarded) {
            return;
        }
        const answer = {
            "choice": choice
        };
        if (message.text.trim() !== "") {
            answer.message = message.text.trim();
        }
        answered(dialogId, answer);
    }

    function submit() {
        if (busy || guarded || !complete) {
            return;
        }
        const answers = {};
        for (let i = 0; i < questions.length; ++i) {
            answers[questions[i].question] = answerOf(i);
        }
        answered(dialogId, {
            "choice": "submit",
            "answers": answers
        });
    }

    Accessible.role: Accessible.Pane
    Accessible.name: kind === "question" ? "Claude asks a question" : kind === "plan" ? "Claude proposes a plan" : "Claude asks for permission: " + (dialog.tool ?? "")

    Rectangle {
        id: card

        width: root.width
        height: content.implicitHeight + 2 * Roost.theme.panelPadding
        radius: Roost.theme.radiusControl
        color: Roost.theme.surface
        border.width: root.activeFocus ? Roost.theme.cursorRingWidth : 1
        border.color: root.activeFocus ? Roost.theme.focus : Roost.theme.attention

        ColumnLayout {
            id: content

            x: Roost.theme.panelPadding
            y: Roost.theme.panelPadding
            width: parent.width - 2 * Roost.theme.panelPadding
            spacing: Roost.theme.panelGap

            Label {
                objectName: "chatDialogTitle"
                Layout.fillWidth: true
                text: root.kind === "question" ? "Claude asks" : root.kind === "plan" ? "Claude proposes a plan" : "Claude asks permission to use " + (root.dialog.tool ?? "")
                font: Roost.theme.groupFont
                color: Roost.theme.textStrong
                elide: Text.ElideRight
            }

            Label {
                objectName: "chatDialogDescription"
                Layout.fillWidth: true
                visible: text !== ""
                text: root.dialog.description ?? ""
                wrapMode: Text.Wrap
                font: Roost.theme.metaFont
                color: Roost.theme.textSecondary
            }

            Rectangle {
                Layout.fillWidth: true
                visible: root.kind === "permission" && (summary.text !== "" || root.rows.length > 0)
                implicitHeight: Math.min(codeColumn.implicitHeight + 16, codeMetrics.lineSpacing * root.maxLines + 16)
                radius: Roost.theme.radiusControl
                color: Roost.theme.codeBackground

                FontMetrics {
                    id: codeMetrics

                    font: Roost.theme.terminalFont
                }

                Flickable {
                    id: codeFlick

                    objectName: "chatDialogCode"
                    anchors.fill: parent
                    anchors.margins: Roost.theme.space
                    clip: true
                    contentWidth: width
                    contentHeight: codeColumn.implicitHeight
                    boundsBehavior: Flickable.StopAtBounds
                    ScrollBar.vertical: ScrollBar {}

                    Column {
                        id: codeColumn

                        width: codeFlick.width
                        spacing: Roost.theme.spaceSmall

                        Text {
                            id: summary

                            objectName: "chatDialogSummary"
                            width: parent.width
                            visible: text !== ""
                            text: root.dialog.summary ?? ""
                            textFormat: Text.PlainText
                            wrapMode: Text.WrapAnywhere
                            font: Roost.theme.terminalFont
                            color: Roost.theme.text
                        }

                        Repeater {
                            model: root.rows

                            Text {
                                required property var modelData

                                objectName: "chatDialogDiffRow"
                                width: codeColumn.width
                                text: modelData.text
                                textFormat: Text.PlainText
                                wrapMode: Text.WrapAnywhere
                                font: Roost.theme.terminalFont
                                color: modelData.kind === "header" ? Roost.theme.textSecondary : root.colorOf(modelData.kind)
                            }
                        }
                    }
                }
            }

            Label {
                objectName: "chatDialogNoSandbox"
                Layout.fillWidth: true
                visible: root.dialog.noSandbox === true
                text: "Runs without the sandbox (dangerouslyDisableSandbox)"
                wrapMode: Text.Wrap
                font: Roost.theme.metaFont
                color: Roost.theme.error
            }

            Label {
                objectName: "chatDialogInBackground"
                Layout.fillWidth: true
                visible: root.dialog.inBackground === true
                text: "Runs in the background (run_in_background)"
                wrapMode: Text.Wrap
                font: Roost.theme.metaFont
                color: Roost.theme.textSecondary
            }

            Flickable {
                id: planFlick

                Layout.fillWidth: true
                Layout.preferredHeight: Math.min(plan.implicitHeight, planMetrics.lineSpacing * root.maxLines)
                visible: root.kind === "plan"
                clip: true
                contentWidth: width
                contentHeight: plan.implicitHeight
                boundsBehavior: Flickable.StopAtBounds
                ScrollBar.vertical: ScrollBar {}

                FontMetrics {
                    id: planMetrics

                    font: Roost.theme.rowFont
                }

                Text {
                    id: plan

                    objectName: "chatDialogPlan"
                    width: planFlick.width
                    text: root.dialog.plan ?? ""
                    textFormat: Text.PlainText
                    wrapMode: Text.Wrap
                    font: Roost.theme.rowFont
                    color: Roost.theme.text
                }
            }

            // The tabs of the questions: a `canvas` strip as the tabs of the
            // layout (TabNode.qml), wrapping onto more rows when narrow.
            Rectangle {
                objectName: "chatDialogTabs"
                Layout.fillWidth: true
                visible: root.tabbed
                implicitHeight: tabFlow.implicitHeight + 2 * Roost.theme.spaceSmall
                radius: Roost.theme.radiusControl
                color: Roost.theme.canvas
                Accessible.role: Accessible.PageTabList
                Accessible.name: "Questions"

                Flow {
                    id: tabFlow

                    x: Roost.theme.spaceSmall
                    y: Roost.theme.spaceSmall
                    width: parent.width - 2 * Roost.theme.spaceSmall
                    spacing: Roost.theme.spaceSmall

                    Repeater {
                        id: tabRepeater

                        model: root.tabbed ? root.questions : []

                        TabButton {
                            id: tab

                            required property var modelData
                            required property int index
                            readonly property bool current: root.shown === index
                            readonly property bool answered: root.answerOf(index) !== ""

                            objectName: "chatDialogTab"
                            checkable: false
                            // One stop of Tab for the row: the current tab.
                            activeFocusOnTab: current
                            focusPolicy: Qt.TabFocus
                            width: Math.min(implicitWidth, tabFlow.width)
                            text: modelData.header !== "" ? modelData.header : "Question " + (index + 1)
                            font: Roost.theme.rowFont
                            horizontalPadding: 12
                            verticalPadding: 6 // grid-exception: 18-style.md, plate of a tab
                            onClicked: root.showTab(index, false)
                            Keys.onLeftPressed: root.showTab(index - 1, true)
                            Keys.onRightPressed: root.showTab(index + 1, true)
                            Keys.onPressed: event => {
                                if (event.key === Qt.Key_Home || event.key === Qt.Key_End) {
                                    root.showTab(event.key === Qt.Key_Home ? 0 : root.questions.length - 1, true);
                                    event.accepted = true;
                                }
                            }
                            Accessible.role: Accessible.PageTab
                            Accessible.name: text + (answered ? ", answered" : ", not answered")
                            Accessible.selected: current
                            ToolTip.visible: hovered && tabText.truncated
                            ToolTip.delay: 600
                            ToolTip.text: text

                            contentItem: RowLayout {
                                spacing: Roost.theme.spaceSmall

                                Icon {
                                    objectName: "chatDialogTabMark"
                                    // Tabler Icons, icons/outline/circle-check.svg and circle.svg (THIRD_PARTY_LICENSES).
                                    paths: tab.answered ? '<path d="M3 12a9 9 0 1 0 18 0a9 9 0 0 0 -18 0"/><path d="M9 12l2 2l4 -4"/>' : '<path d="M3 12a9 9 0 1 0 18 0a9 9 0 1 0 -18 0"/>'
                                    size: Math.round(16 * Roost.theme.fontScale)
                                    color: tabText.color
                                }

                                Text {
                                    id: tabText

                                    objectName: "chatDialogTabText"
                                    Layout.fillWidth: true
                                    text: tab.text
                                    font: tab.font
                                    elide: Text.ElideRight
                                    verticalAlignment: Text.AlignVCenter
                                    color: tab.current ? Roost.theme.focus : tab.hovered ? Roost.theme.text : Roost.theme.textSecondary
                                }
                            }

                            background: Rectangle {
                                radius: Roost.theme.radiusControl
                                color: tab.current ? Roost.theme.surface : tab.hovered ? Roost.theme.hoverBackground : "transparent"

                                Rectangle {
                                    objectName: "focusRing"
                                    anchors.fill: parent
                                    anchors.margins: -(2 + Roost.theme.cursorRingWidth)
                                    visible: tab.visualFocus
                                    radius: parent.radius + 2 + Roost.theme.cursorRingWidth
                                    color: "transparent"
                                    border.width: Roost.theme.cursorRingWidth
                                    border.color: Roost.theme.focus
                                }
                            }
                        }
                    }
                }
            }

            Repeater {
                id: questionRepeater

                model: root.kind === "question" ? root.questions : []

                ColumnLayout {
                    id: questionBlock

                    required property var modelData
                    required property int index

                    function focusFirst() {
                        optionRepeater.itemAt(0).forceActiveFocus(Qt.TabFocusReason);
                    }

                    objectName: "chatDialogQuestion"
                    Layout.fillWidth: true
                    visible: !root.tabbed || root.shown === index
                    spacing: 2

                    Label {
                        Layout.fillWidth: true
                        // With tabs the header is the tab.
                        visible: text !== "" && !root.tabbed
                        text: questionBlock.modelData.header
                        font: Roost.theme.metaFont
                        color: Roost.theme.textSecondary
                    }

                    Label {
                        Layout.fillWidth: true
                        text: questionBlock.modelData.question
                        wrapMode: Text.Wrap
                        font: Roost.theme.rowFont
                        color: Roost.theme.textStrong
                    }

                    Repeater {
                        id: optionRepeater

                        model: questionBlock.modelData.options

                        RoostCheckBox {
                            required property var modelData

                            objectName: "chatDialogOption"
                            Layout.fillWidth: true
                            round: !questionBlock.modelData.multiSelect
                            text: modelData.label
                            description: modelData.description ?? ""
                            checked: (root.picked[questionBlock.index] ?? []).indexOf(modelData.label) >= 0
                            onToggled: root.pick(questionBlock.index, modelData.label, checked)
                        }
                    }

                    RoostCheckBox {
                        objectName: "chatDialogOther"
                        Layout.fillWidth: true
                        round: !questionBlock.modelData.multiSelect
                        text: "Other"
                        checked: root.otherOn[questionBlock.index] === true
                        onToggled: root.setOther(questionBlock.index, checked)
                    }

                    RoostField {
                        objectName: "chatDialogOtherText"
                        Layout.fillWidth: true
                        visible: root.otherOn[questionBlock.index] === true
                        placeholderText: "Your answer"
                        text: root.otherText[questionBlock.index] ?? ""
                        onTextEdited: {
                            const next = Object.assign({}, root.otherText);
                            next[questionBlock.index] = text;
                            root.otherText = next;
                        }
                    }
                }
            }

            RoostField {
                id: message

                objectName: "chatDialogMessage"
                Layout.fillWidth: true
                visible: root.kind !== "question"
                placeholderText: root.kind === "plan" ? "Message to Claude when you keep planning (optional)" : "Message to Claude when you deny (optional)"
                Accessible.name: placeholderText
            }

            Label {
                objectName: "chatDialogAlways"
                Layout.fillWidth: true
                visible: root.kind === "permission" && root.suggestions.length > 0
                text: "Allow always will: " + root.suggestions.join("; ")
                wrapMode: Text.Wrap
                font: Roost.theme.metaFont
                color: Roost.theme.textSecondary
            }

            Label {
                objectName: "chatDialogError"
                Layout.fillWidth: true
                visible: root.error !== ""
                text: root.error
                wrapMode: Text.Wrap
                font: Roost.theme.metaFont
                color: Roost.theme.error
            }

            Flow {
                Layout.fillWidth: true
                spacing: Roost.theme.rowGap

                RoostButton {
                    objectName: "chatDialogAllow"
                    visible: root.kind === "permission"
                    enabled: !root.busy && !root.guarded
                    text: "Allow"
                    variant: "primary"
                    onClicked: root.choose("allow")
                }

                RoostButton {
                    objectName: "chatDialogAllowAlways"
                    visible: root.kind === "permission" && root.suggestions.length > 0
                    enabled: !root.busy && !root.guarded
                    text: "Allow always"
                    onClicked: root.choose("allowAlways")
                }

                RoostButton {
                    objectName: "chatDialogDeny"
                    visible: root.kind === "permission"
                    enabled: !root.busy && !root.guarded
                    text: "Deny"
                    onClicked: root.choose("deny")
                }

                RoostButton {
                    objectName: "chatDialogSubmit"
                    visible: root.kind === "question"
                    enabled: !root.busy && !root.guarded && root.complete
                    text: "Submit"
                    variant: "primary"
                    onClicked: root.submit()
                }

                RoostButton {
                    objectName: "chatDialogApprove"
                    visible: root.kind === "plan"
                    enabled: !root.busy && !root.guarded
                    text: "Approve"
                    variant: "primary"
                    onClicked: root.choose("approve")
                }

                RoostButton {
                    objectName: "chatDialogKeepPlanning"
                    visible: root.kind === "plan"
                    enabled: !root.busy && !root.guarded
                    text: "Keep planning"
                    onClicked: root.choose("keepPlanning")
                }
            }
        }
    }
}
