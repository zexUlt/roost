import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import Roost.Api

// The bottom area of the window (design.md §6, §18): a row
// under the layout and above the problems strip and the status bar, as wide as
// the window, `surface`, with a hairline of `line` on top that is also the
// divider: dragging it changes the height. Closed (`panel` is null) it is not
// there and takes no room. Open it has a header, the title of the panel and a
// close button, and under it the panel, clipped to its place.
//
// `panel` is what roost::BottomPanels writes: {pluginId, id, fullId, title,
// item} for the panel that is current, `item` the live root of its instance
// (the loader owns it, the area only parents it), or null. `above` is the item
// the height is taken from: the area never leaves it less than its own minimum
// size.
//
// The height is at least the header and a few lines of the window's font, and
// at most what leaves `above` its minimum. A window that is made lower than the
// rows need is not possible: the column of Main.qml adds the minimum of the
// area to the minimum of the window while it is open.
Item {
    id: area

    property var panel: null
    property Item above: null

    readonly property bool open: !!panel && !!panel.item
    // The user pressed the close button.
    signal closeRequested
    // The user let go of the divider after moving it: `draggedHeight` is the
    // one the area keeps (roost::BottomPanels stores it). Also sent when the
    // area closes in the middle of the drag; `draggedHeight` is then what it
    // was before the drag.
    signal dragFinished
    // The panel in the body is another one, or none: one that had the keyboard
    // is out of the window now, and the keyboard is nowhere.
    signal panelItemChanged

    // The keyboard is in the panel of the area: its ring is drawn, and the
    // rings of the cards of the layout are not (LayoutView.bottomFocused). It
    // is held like the ring of a card: a popup, the palette or an inactive
    // window take the keyboard away without moving it, so only an item of the
    // area sets it and only a panel of the layout (or a closed area) clears it.
    property bool focused: false

    onOpenChanged: {
        if (!open) {
            focused = false;
        }
    }

    Connections {
        target: area.Window.window

        function onActiveFocusItemChanged() {
            for (let item = area.Window.activeFocusItem; item !== null; item = item.parent) {
                if (item === area) {
                    area.focused = area.open;
                    return;
                }
                if (item.objectName === "panelSlot" || item.objectName === "shellPanel") {
                    area.focused = false;
                    return;
                }
            }
        }
    }

    // The room above and below a line of text in the header, and at its ends.
    readonly property int verticalPadding: 4
    readonly property int horizontalPadding: 8
    // The lines the body is at least as high as, and those it has at first.
    readonly property int minimumLines: 3
    readonly property int defaultLines: 10
    // How far from the line a press still takes the divider (as SplitNode.qml).
    readonly property int handleGrab: 2

    readonly property real lineHeight: probe.implicitHeight
    readonly property real headerHeight: lineHeight + 2 * verticalPadding
    readonly property real minimumAreaHeight: 1 + headerHeight + minimumLines * lineHeight
    readonly property real defaultAreaHeight: 1 + headerHeight + defaultLines * lineHeight
    // The height the user dragged to; -1 until the first drag.
    property real draggedHeight: -1
    readonly property real wantedHeight: Math.max(minimumAreaHeight, draggedHeight >= 0 ? draggedHeight : defaultAreaHeight)

    // The most the area may be now: what it has and `above` has, less the
    // minimum of `above`.
    function maximumAreaHeight() {
        if (above === null) {
            return wantedHeight;
        }
        return Math.max(minimumAreaHeight, above.height + height - above.Layout.minimumHeight);
    }

    // The height the user asks for with the divider, held between the minimum
    // of the area and its maximum.
    function dragTo(height) {
        draggedHeight = Math.max(minimumAreaHeight, Math.min(maximumAreaHeight(), height));
    }

    visible: open
    Layout.fillWidth: true
    Layout.minimumHeight: open ? minimumAreaHeight : 0
    // A Layout item that does not fill is held at its preferred height, and
    // that height would be in the minimum of the window; as a filling item
    // with no stretch the area has its own minimum there and keeps its
    // preferred height, the layout (stretch 1) takes the rest.
    Layout.fillHeight: true
    Layout.verticalStretchFactor: 0
    Layout.preferredHeight: open ? wantedHeight : 0

    // The window's font gives the height of a line: a Label has it, an Item
    // has none.
    Label {
        id: probe

        visible: false
        text: "Ag"
    }

    Rectangle {
        anchors.fill: parent
        color: Roost.theme.surface
    }

    Rectangle {
        objectName: "bottomPanelLine"
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        height: 1
        color: Roost.theme.line
    }

    RowLayout {
        id: header

        objectName: "bottomPanelHeader"
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        anchors.topMargin: 1
        anchors.leftMargin: area.horizontalPadding
        anchors.rightMargin: area.horizontalPadding
        height: area.headerHeight
        spacing: 8

        Label {
            objectName: "bottomPanelTitle"
            Layout.fillWidth: true
            text: area.panel ? area.panel.title : ""
            color: Roost.theme.textSecondary
            elide: Text.ElideRight
        }

        ToolbarButton {
            objectName: "bottomPanelClose"
            Layout.preferredHeight: area.headerHeight
            implicitHeight: area.headerHeight
            leftPadding: 8
            rightPadding: 8
            // A press does not take the keyboard from the panel or the layout.
            focusPolicy: Qt.NoFocus
            Accessible.name: "Close panel"
            ToolTip.visible: hovered
            ToolTip.delay: 600
            ToolTip.text: "Close panel"

            // Tabler Icons, icons/outline/x.svg (THIRD_PARTY_LICENSES).
            contentItem: Item {}

            Icon {
                objectName: "bottomPanelCloseIcon"
                anchors.centerIn: parent
                color: parent.hovered ? Roost.theme.text : Roost.theme.textSecondary
                paths: '<path d="M18 6l-12 12"/><path d="M6 6l12 12"/>'
            }
            onClicked: area.closeRequested()
        }
    }

    // The place of the panel: it is cut at the edges, so that a panel cannot
    // draw over the header or the rows around the area.
    Item {
        id: body

        objectName: "bottomPanelBody"
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: header.bottom
        anchors.bottom: parent.bottom
        clip: true

        // The item that is in the body now; the loader deletes it, not this
        // area.
        property Item hosted: null
        property Item page: area.open ? area.panel.item : null

        function attach() {
            if (hosted !== null && hosted !== page) {
                hosted.anchors.fill = undefined;
                hosted.parent = null;
            }
            hosted = page;
            if (page !== null) {
                page.parent = body;
                page.anchors.fill = body;
            }
        }

        onPageChanged: {
            attach();
            area.panelItemChanged();
        }
        Component.onCompleted: attach()
    }

    // The ring of the cards, inside the frame of the area over the body: the
    // strips below and the edges of the window would cut it outside.
    PanelRing {
        objectName: "bottomPanelRing"
        frameRadius: 0
        inside: true
        visible: area.focused
    }

    // The divider: the line on top and a few pixels to either side of it.
    MouseArea {
        id: handle

        property real pressY: 0
        property real pressHeight: 0
        // `draggedHeight` at the press: what a cancelled drag goes back to.
        property real pressDragged: -1
        // The divider moved since the press.
        property bool moved: false

        function finish() {
            if (moved) {
                moved = false;
                // The area went in the middle of the drag (a plugin closed it,
                // or the user did): the drag is cancelled, and the height is
                // the one from before it, not the one the drag reached.
                if (!area.open) {
                    area.draggedHeight = pressDragged;
                }
                area.dragFinished();
            }
        }

        objectName: "bottomPanelHandle"
        anchors.left: parent.left
        anchors.right: parent.right
        y: -area.handleGrab
        height: 1 + 2 * area.handleGrab
        cursorShape: Qt.SplitVCursor
        preventStealing: true
        onPressed: mouse => {
            pressY = mapToItem(null, mouse.x, mouse.y).y;
            pressHeight = area.height;
            pressDragged = area.draggedHeight;
            moved = false;
        }
        onPositionChanged: mouse => {
            if (pressed) {
                moved = true;
                area.dragTo(pressHeight - (mapToItem(null, mouse.x, mouse.y).y - pressY));
            }
        }
        onReleased: finish()
        onCanceled: finish()
    }
}
