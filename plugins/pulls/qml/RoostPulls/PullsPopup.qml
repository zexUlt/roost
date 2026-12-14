import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Roost.Api

// The pull requests of one session as a list in a popup (design.md §6, the
// head of the terminal). `pulls` is the list of the document of the plugin
// `pulls` for the session ([{number, title, state, draft, url, checks,
// review, status}]); the popup sorts it, shows a row for each and summarizes the
// worst state for the button that opens it. Parent it to that button: it
// opens below it, with its right edge on the button's. Up and Down move the
// cursor, Enter opens the pull request in the browser (https only) and
// closes, Escape or a press outside closes; the keyboard goes back where it
// was.
Popup {
    id: root

    // The pull requests of the session, as the document has them.
    property var pulls: []
    // Why there is no state to show (gh missing or not logged in), the line
    // `problem` of the document; empty when nothing is wrong. Shown at the
    // bottom.
    property string problem: ""
    // The room the popup may take: the panel's width less its margins.
    property real maxWidth: 480

    // The pull requests by what needs a look first (failing, changes
    // requested, pending, passing, draft, merged, closed), then the larger
    // number first. Each: {number, ref, title, url, word, rank}.
    readonly property var rows: {
        const repos = new Set();
        const listed = (pulls ?? []).map(pull => {
            // The repository is `repo` of the entry (a source that is no
            // GitHub has no owner/name in its address); the address is the
            // fallback, as it is there before gh has answered.
            const repo = pull.repo ? String(pull.repo) : String(pull.url).split("/").slice(3, 5).join("/");
            repos.add(repo);
            return {
                "pull": pull,
                "repo": repo.split("/").pop()
            };
        });
        const several = repos.size > 1;
        return listed.map(item => {
            const said = classify(item.pull);
            return {
                "number": item.pull.number,
                "ref": (several && item.repo !== "" ? item.repo : "") + "#" + item.pull.number,
                "title": String(item.pull.title ?? ""),
                "url": String(item.pull.url ?? ""),
                "word": said.word,
                "rank": said.rank
            };
        }).sort((a, b) => a.rank - b.rank || b.number - a.number);
    }
    readonly property int count: rows.length
    // What the button says of the worst state: "failing", "changes" or
    // "pending" with the number of pull requests in it; empty when none of
    // them needs a look.
    readonly property var worst: {
        if (rows.length === 0 || rows[0].rank > 2) {
            return null;
        }
        return {
            "word": rows[0].word,
            "count": rows.filter(row => row.rank === rows[0].rank).length
        };
    }
    readonly property color worstColor: worst === null ? Roost.theme.textSecondary : wordColor(worst.word)
    // One mark for the narrow button, where the word does not fit.
    readonly property string worstGlyph: worst === null ? "" : {
        "failing": "✗",
        "changes": "!",
        "pending": "…"
    }[worst.word]
    readonly property int rowHeight: 34
    readonly property int maxRows: 10

    // The state word and the rank of a pull request.
    function classify(pull) {
        // No answer of gh for it: `loading…` until the first one, then a word
        // only if gh answered (an error is `unknown`); without gh the line at
        // the bottom says why, and the row has no word.
        if (pull.status === "loading") {
            return {
                "word": "loading…",
                "rank": 7
            };
        }
        if (pull.status === "nogh") {
            return {
                "word": "",
                "rank": 7
            };
        }
        if (pull.state === "merged") {
            return {
                "word": "merged",
                "rank": 5
            };
        }
        if (pull.state === "closed") {
            return {
                "word": "closed",
                "rank": 6
            };
        }
        if (pull.state !== "open") {
            return {
                "word": "unknown",
                "rank": 7
            };
        }
        if (pull.checks === "failing") {
            return {
                "word": "failing",
                "rank": 0
            };
        }
        if (pull.review === "changes_requested") {
            return {
                "word": "changes",
                "rank": 1
            };
        }
        if (pull.checks === "pending") {
            return {
                "word": "pending",
                "rank": 2
            };
        }
        if (pull.draft === true) {
            return {
                "word": "draft",
                "rank": 4
            };
        }
        return {
            "word": pull.checks === "passing" ? "passing" : "open",
            "rank": 3
        };
    }

    // The colour never carries the state alone: the word and the icon say it.
    function wordColor(word) {
        if (word === "failing") {
            return Roost.theme.stateFailed;
        }
        if (word === "changes" || word === "pending") {
            return Roost.theme.attention;
        }
        return word === "passing" || word === "open" ? Roost.theme.textSecondary : Roost.theme.textMuted;
    }

    // Tabler Icons, icons/outline.
    function iconPaths(word) {
        const circle = '<path d="M12 12m-9 0a9 9 0 1 0 18 0a9 9 0 1 0 -18 0"/>';
        const node = (x, y) => '<path d="M' + x + ' ' + y + 'm-2 0a2 2 0 1 0 4 0a2 2 0 1 0 -4 0"/>';
        switch (word) {
        case "failing":
            return circle + '<path d="M10 10l4 4m0 -4l-4 4"/>';
        case "changes":
            return circle + '<path d="M12 8v4"/><path d="M12 16h.01"/>';
        case "pending":
            return circle + '<path d="M12 7v5l3 3"/>';
        case "passing":
            return circle + '<path d="M9 12l2 2l4 -4"/>';
        case "draft":
            return node(6, 18) + node(18, 18) + '<path d="M6 6v8"/><path d="M18 6h.01"/><path d="M18 11h.01"/>';
        case "merged":
            return node(7, 18) + node(7, 6) + node(17, 12) + '<path d="M7 8l0 8"/><path d="M7 8a4 4 0 0 0 4 4h4"/>';
        case "closed":
            return node(6, 18) + node(6, 6) + '<path d="M6 8l0 8"/><path d="M16 4l4 4m0 -4l-4 4"/><path d="M18 12v6"/>';
        case "unknown":
            return circle + '<path d="M12 16v.01"/><path d="M12 13a2 2 0 0 0 .914 -3.782a1.98 1.98 0 0 0 -2.414 .483"/>';
        default:
            return node(6, 18) + node(6, 6) + node(18, 18) + '<path d="M6 8l0 8"/><path d="M11 6h5a2 2 0 0 1 2 2v8"/><path d="M14 9l-3 -3l3 -3"/>';
        }
    }

    // Opens the pull request of the row in the browser, only a web address:
    // the url is what `gh` printed.
    function openRow(row) {
        if (row >= 0 && row < rows.length && rows[row].url.startsWith("https://")) {
            Qt.openUrlExternally(rows[row].url);
        }
    }

    objectName: "pullsPopup"
    width: Math.min(480, maxWidth)
    x: parent ? parent.width - width : 0
    y: parent ? parent.height + 4 : 0
    padding: 4
    focus: true
    // Modal as the palette: a press outside closes and does not act on what
    // lies under it, and the keyboard goes back where it was.
    modal: true
    Overlay.modal: Rectangle {
        color: Roost.theme.scrim
    }
    closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
    // The focus is set once the popup is open (not in onAboutToShow: the
    // scope is not ready), the cursor is on the first row.
    onOpened: {
        list.currentIndex = root.count > 0 ? 0 : -1;
        list.forceActiveFocus();
    }

    // The button that holds the popup is gone with the last pull request.
    onCountChanged: {
        if (count === 0) {
            close();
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

    contentItem: ColumnLayout {
        spacing: 4

        ListView {
            id: list

            objectName: "pullsList"
            Layout.fillWidth: true
            Layout.preferredHeight: Math.max(1, Math.min(root.count, root.maxRows)) * root.rowHeight
            model: root.rows
            clip: true
            boundsBehavior: Flickable.StopAtBounds
            keyNavigationEnabled: false
            highlightMoveDuration: 0
            ScrollBar.vertical: ScrollBar {}
            Accessible.role: Accessible.List
            Accessible.name: "Pull requests"

            Keys.onUpPressed: currentIndex = Math.max(0, currentIndex - 1)
            Keys.onDownPressed: currentIndex = Math.min(count - 1, currentIndex + 1)
            Keys.onReturnPressed: accept()
            Keys.onEnterPressed: accept()

            function accept() {
                root.openRow(currentIndex);
                root.close();
            }

            delegate: Item {
                id: row

                required property int index
                required property var modelData
                readonly property color tint: root.wordColor(modelData.word)
                readonly property string summary: [modelData.ref + (modelData.title === "" ? "" : " " + modelData.title), modelData.word].filter(part => part !== "").join(", ")

                objectName: "pullRow"
                width: ListView.view.width
                height: root.rowHeight
                Accessible.role: Accessible.ListItem
                Accessible.name: summary

                Rectangle {
                    anchors.fill: parent
                    radius: Roost.theme.radiusControl
                    color: row.ListView.isCurrentItem ? Roost.theme.hoverBackground : "transparent"
                }

                RowLayout {
                    anchors.fill: parent
                    anchors.leftMargin: 8
                    anchors.rightMargin: 8
                    spacing: 8

                    Image {
                        objectName: "pullIcon"
                        Layout.preferredWidth: 16
                        Layout.preferredHeight: 16
                        sourceSize: Qt.size(16, 16)
                        source: "data:image/svg+xml;utf8," + encodeURIComponent('<svg xmlns="http://www.w3.org/2000/svg" width="24" height="24" viewBox="0 0 24 24" fill="none" stroke="rgb(' + Math.round(row.tint.r * 255) + "," + Math.round(row.tint.g * 255) + "," + Math.round(row.tint.b * 255) + ')" stroke-width="2" stroke-linecap="round" stroke-linejoin="round">' + root.iconPaths(row.modelData.word) + "</svg>")
                    }

                    Text {
                        text: row.modelData.ref
                        textFormat: Text.PlainText
                        font: Roost.theme.rowFont
                        color: Roost.theme.text
                    }

                    Text {
                        Layout.fillWidth: true
                        Layout.minimumWidth: 0
                        text: row.modelData.title
                        textFormat: Text.PlainText
                        font: Roost.theme.rowFont
                        color: Roost.theme.text
                        elide: Text.ElideRight
                    }

                    Text {
                        text: row.modelData.word
                        textFormat: Text.PlainText
                        font: Roost.theme.metaFont
                        color: row.tint
                    }
                }

                HoverHandler {
                    id: hover

                    onHoveredChanged: {
                        if (hovered) {
                            list.currentIndex = row.index;
                        }
                    }
                }

                TapHandler {
                    onTapped: {
                        list.currentIndex = row.index;
                        list.accept();
                    }
                }

                ToolTip.visible: hover.hovered && row.modelData.title !== ""
                ToolTip.text: row.modelData.title
                ToolTip.delay: 600
            }

            Text {
                anchors.centerIn: parent
                visible: root.count === 0
                text: "No pull requests"
                font: Roost.theme.rowFont
                color: Roost.theme.textMuted
            }
        }

        Text {
            objectName: "pullsProblem"
            Layout.fillWidth: true
            Layout.leftMargin: 8
            Layout.rightMargin: 8
            Layout.bottomMargin: 4
            visible: root.problem !== ""
            text: root.problem
            textFormat: Text.PlainText
            wrapMode: Text.Wrap
            font: Roost.theme.metaFont
            color: Roost.theme.attention
            Accessible.role: Accessible.StaticText
            Accessible.name: text
        }
    }
}
