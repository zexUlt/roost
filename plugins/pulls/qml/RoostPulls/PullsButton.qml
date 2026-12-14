import QtQuick
import QtQuick.Controls
import Roost.Api

// The button of the pull requests of a session, with the list it opens
// (PullsPopup) below it, fed by PullsFeed: what the head of the terminal and
// the chat panel show. `session` is a SessionRef {agent, id} or null; the
// button is not there while the session has no pull request. `show()` opens
// the list (the command pulls.show); `room` is the width that the button may
// take before it goes compact (`7` and a `circle-x` icon instead of `7 · 1 failing`), `maxWidth`
// the room of the popup.
//
// A quiet button: no fill, `hoverBackground` under the mouse, 34 high,
// `radiusControl`. Not FormButton of the shell: a plugin does not import it,
// and it takes the focus (it takes none, so a click leaves the keyboard where
// it was). The picture is an `Icon` in the colour of the text.
// Tabler Icons, icons/outline/git-pull-request.svg (THIRD_PARTY_LICENSES).
Button {
    id: control

    objectName: "pullsButton"

    property var session: null
    property real room: Infinity
    property real maxWidth: 480

    readonly property var pulls: feed.map[session ? session.agent + "/" + session.id : ""] ?? []
    readonly property int count: popup.count
    readonly property var worst: popup.worst
    readonly property string full: popup.count + (worst ? " · " + worst.count + " " + worst.word : "")
    readonly property string compact: popup.count + (worst && popup.worstGlyph !== "" ? " " + popup.worstGlyph : "")
    // The failing mark of the narrow caption: Tabler Icons, icons/outline/circle-x.svg (THIRD_PARTY_LICENSES).
    readonly property bool failMark: narrow && worst !== null && worst.word === "failing"
    readonly property bool narrow: room < 16 + 6 + fullMetrics.width + 20
    // What the button says: the full words, or the compact form when narrow.
    readonly property string caption: narrow ? compact : full
    readonly property color textColor: worst ? popup.worstColor : control.hovered ? Roost.theme.text : Roost.theme.textSecondary
    readonly property string paths: '<path d="M6 18m-2 0a2 2 0 1 0 4 0a2 2 0 1 0 -4 0"/><path d="M6 6m-2 0a2 2 0 1 0 4 0a2 2 0 1 0 -4 0"/><path d="M18 18m-2 0a2 2 0 1 0 4 0a2 2 0 1 0 -4 0"/><path d="M6 8l0 8"/><path d="M11 6h5a2 2 0 0 1 2 2v8"/><path d="M14 9l-3 -3l3 -3"/>'

    // Nothing without a session that has one.
    function show() {
        if (popup.count > 0 && !popup.visible) {
            popup.open();
        }
    }

    visible: popup.count > 0
    implicitHeight: 34
    leftPadding: 10
    rightPadding: 10
    text: "Pull requests"
    Accessible.name: "Pull requests: " + full
    focusPolicy: Qt.NoFocus
    font: Roost.theme.rowFont
    ToolTip.visible: hovered
    ToolTip.text: "Show the pull requests of the session"
    ToolTip.delay: 600
    onClicked: show()

    PullsFeed {
        id: feed
    }

    PullsPopup {
        id: popup

        pulls: control.pulls
        problem: feed.problem
        maxWidth: control.maxWidth
    }

    TextMetrics {
        id: fullMetrics

        font: Roost.theme.rowFont
        text: control.full
    }

    contentItem: Item {
        implicitWidth: 16 + 6 + captionLabel.implicitWidth + (control.failMark ? 4 + 14 : 0)
        implicitHeight: 16

        Icon {
            objectName: "buttonIcon"
            anchors.left: parent.left
            anchors.verticalCenter: parent.verticalCenter
            color: control.textColor
            paths: control.paths
        }

        Text {
            id: captionLabel

            objectName: "buttonCaption"
            anchors.left: parent.left
            anchors.leftMargin: 22
            anchors.verticalCenter: parent.verticalCenter
            text: control.caption
            font: control.font
            color: control.textColor
        }

        Icon {
            objectName: "failingMark"
            visible: control.failMark
            anchors.left: captionLabel.right
            anchors.leftMargin: 4
            anchors.verticalCenter: parent.verticalCenter
            size: 14
            color: control.textColor
            paths: '<path d="M3 12a9 9 0 1 0 18 0a9 9 0 1 0 -18 0"/><path d="M10 10l4 4m0 -4l-4 4"/>'
        }
    }

    background: Rectangle {
        radius: Roost.theme.radiusControl
        color: control.down ? Roost.theme.pressedBackground : control.hovered ? Roost.theme.hoverBackground : "transparent"
    }
}
