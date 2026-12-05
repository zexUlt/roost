import QtQuick
import QtQuick.Controls
import Roost.Api

// A split of the layout: its children side by side or stacked. The divider is
// as thin as the gap of the fixed row it replaces, but is grabbed a few pixels
// to either side of the line; dragging it changes the sizes, and the new sizes
// are reported when the drag ends.
//
// Children of size "fill" share what the fixed ones leave, equally. A
// SplitView lets only one item fill, the last "fill" child: the others are
// given their share as a preferred size, which follows the size of the split.
// On a report, if no "fill" child but the filling one is off its share, all
// of them are "fill" again, so that a drag of a fixed divider does not turn
// the shares into pixels; if one is, every "fill" child but the filling one is
// reported in pixels, so that the ones the user did not touch stay as they are.
//
// A child with nothing to show (`hidden`: the lists the user hid) is not shown
// and takes no room, and the others share its place. Its size stays in the
// document: it is reported as it was. When no child that is shown is of size
// "fill", the last one that is shown takes the room.
SplitView {
    id: split

    // Set by the LayoutNode that loads this by file name.
    property var node: null
    property var view: null
    property var path: []
    // The split is in a stack of tabs: no card under it shows the gap, so the
    // divider is the line it was before the cards.
    property bool stacked: false

    orientation: split.node !== null && !split.node.horizontal ? Qt.Vertical : Qt.Horizontal

    // The handle lies in the gap between two cards and draws nothing; in a
    // stack it is a line of 1 px.
    readonly property int handleSize: split.stacked ? 1 : Roost.theme.panelGap
    // How far from the handle a press still takes the divider. The #224 catch
    // is 2 px to either side of the line the divider was; the edge of a card
    // is that line now, so the zone reaches 2 px into each card, where lie
    // the outline and a pixel of the surface, under the content (the terminal
    // keeps `cornerInset` off the edge).
    readonly property int handleGrab: 2
    readonly property bool horizontal: split.node !== null && split.node.horizontal

    handle: Item {
        objectName: "splitHandle"
        implicitWidth: split.handleSize
        implicitHeight: split.handleSize

        Rectangle {
            visible: split.stacked
            anchors.fill: parent
            color: Roost.theme.line
        }

        // SplitView finds the divider with contains(). The mask widens the
        // area that takes a press by `handleGrab` to either side of the item.
        containmentMask: QtObject {
            function contains(point: point): bool {
                const along = split.horizontal ? point.x : point.y;
                const across = split.horizontal ? point.y : point.x;
                const length = split.horizontal ? split.height : split.width;
                return along >= -split.handleGrab && along < split.handleSize + split.handleGrab && across >= 0 && across < length;
            }
        }
    }

    // The children that are shown (not hidden), by index of the node. The
    // Instantiator may count more children than the node has for a moment
    // when the model is replaced: such an index is not hidden.
    function shownAt(i) {
        return split.node !== null && split.node.children[i]?.hidden !== true;
    }
    readonly property int shownCount: {
        let count = 0;
        const total = split.node !== null ? split.node.children.length : 0;
        for (let i = 0; i < total; ++i) {
            if (split.shownAt(i)) {
                ++count;
            }
        }
        return count;
    }

    // The children of size "fill" that are shown: how many, and which one
    // fills the rest (the last one that is shown if none is of size "fill").
    readonly property int fillCount: {
        let count = 0;
        const total = split.node !== null ? split.node.children.length : 0;
        for (let i = 0; i < total; ++i) {
            if (split.shownAt(i) && (split.node.sizes[i] ?? 0) <= 0) {
                ++count;
            }
        }
        return count;
    }
    readonly property int lastFill: {
        const total = split.node !== null ? split.node.children.length : 0;
        for (let i = total - 1; i >= 0; --i) {
            if (split.shownAt(i) && (split.node.sizes[i] ?? 0) <= 0) {
                return i;
            }
        }
        for (let i = total - 1; i >= 0; --i) {
            if (split.shownAt(i)) {
                return i;
            }
        }
        return -1;
    }

    // The direction decides which side of a child counts as the length.
    onHorizontalChanged: split.recount()

    // The pixels of the children that are not "fill" (set by recount), each
    // counted as its document size or its minimum, whichever is more: that is
    // what is shown. `minimums` is the minimum along the split of every child
    // (0 for one that is not shown), also set by recount.
    property real fixedTotal: 0
    property var minimums: []

    // The share of each "fill" child in what is left, by index of the child
    // (-1 for the others): equal, but not under the minimum of the child; a
    // child whose minimum is above the equal share keeps its minimum, and the
    // others share the rest equally.
    readonly property var fillShares: {
        const shares = [];
        const total = split.node !== null ? split.node.children.length : 0;
        for (let i = 0; i < total; ++i) {
            shares.push(-1);
        }
        if (split.fillCount < 2 || split.shownCount < 1) {
            return shares;
        }
        let room = (split.horizontal ? split.width : split.height) - split.fixedTotal - (split.shownCount - 1) * split.handleSize;
        let open = [];
        for (let i = 0; i < total; ++i) {
            if (split.shownAt(i) && (split.node.sizes[i] ?? 0) <= 0) {
                open.push(i);
            }
        }
        let settled = false;
        while (!settled && open.length > 0) {
            settled = true;
            const equal = Math.floor(room / open.length);
            for (const i of open) {
                const least = Math.max(40, split.minimums[i] ?? 0);
                if (least > equal) {
                    shares[i] = least;
                    room -= least;
                    open = open.filter(j => j !== i);
                    settled = false;
                    break;
                }
            }
            if (settled) {
                for (const i of open) {
                    shares[i] = Math.max(40, equal);
                }
            }
        }
        return shares;
    }

    // What the children that are shown need, with the handles between them:
    // the sum along the split, the largest across it. A child takes the room
    // its own minimum says (LayoutNode); the sizes of the document are kept.
    property real minimumWidth: 40
    property real minimumHeight: 40

    function recount() {
        let along = 0;
        let across = 40;
        let shown = 0;
        for (let i = 0; i < children.count; ++i) {
            const child = children.objectAt(i);
            if (child === null || child.gone || child.collapsed) {
                continue;
            }
            along += split.horizontal ? child.minWidth : child.minHeight;
            across = Math.max(across, split.horizontal ? child.minHeight : child.minWidth);
            ++shown;
        }
        along += Math.max(0, shown - 1) * split.handleSize;
        split.minimumWidth = split.horizontal ? Math.max(40, along) : across;
        split.minimumHeight = split.horizontal ? across : Math.max(40, along);

        let total = 0;
        const minimums = [];
        for (let i = 0; i < children.count; ++i) {
            const child = children.objectAt(i);
            // Not created yet (the Instantiator builds several delegates), or
            // removed and waiting to be deleted.
            if (child === null || child.gone || child.collapsed) {
                minimums.push(0);
                continue;
            }
            minimums.push(split.horizontal ? child.minWidth : child.minHeight);
            total += child.fixedPx;
        }
        split.minimums = minimums;
        split.fixedTotal = total;
    }

    // The sizes as they are now: pixels, 0 for a child that takes the rest.
    function reportSizes() {
        const pixelsOf = i => {
            const child = children.objectAt(i);
            return Math.round(split.horizontal ? child.width : child.height);
        };
        // What the document has: for a child that is not shown, and for the
        // one that takes the room only because no other child of size "fill"
        // is shown.
        const keptAt = i => !split.shownAt(i) || (i === split.lastFill && !children.objectAt(i).fills);
        // A "fill" child other than the filling one is off its share: the
        // user dragged a divider between "fill" children.
        let moved = false;
        for (let i = 0; i < children.count; ++i) {
            if (split.shownAt(i) && children.objectAt(i).fills && i !== split.lastFill && Math.abs(pixelsOf(i) - split.fillShares[i]) > 1) {
                moved = true;
            }
        }
        const sizes = [];
        for (let i = 0; i < children.count; ++i) {
            if (keptAt(i)) {
                sizes.push(split.node.sizes[i] ?? 0);
                continue;
            }
            const fillsAsBefore = children.objectAt(i).fills && (i === split.lastFill || !moved);
            sizes.push(fillsAsBefore ? 0 : pixelsOf(i));
        }
        split.view.splitResized(split.path, sizes);
    }

    onResizingChanged: {
        if (!split.resizing) {
            split.reportSizes();
        }
    }

    // An Instantiator, not a Repeater: the objects of a Repeater's delegate
    // have no QObject parent, and the window's objects are found from its
    // root (findChildren) by tools and tests; the Instantiator is the parent
    // of what it makes. The visual parent is the content item of the split.
    Instantiator {
        id: children

        model: split.node !== null ? split.node.children : []

        // A new layout replaces the nodes, and the old ones are deleted only
        // when the event loop gets to them. Until then the split lays them out
        // beside the new ones, which are squeezed to their minimum, and a
        // terminal in one of them opens a session of a few columns.
        onObjectRemoved: (index, object) => {
            object.gone = true;
            object.visible = false;
            split.recount();
        }
        onObjectAdded: split.recount()

        delegate: LayoutNode {
            objectName: "layoutNode"
            required property int index
            required property var modelData

            parent: split.contentItem
            stacked: split.stacked

            // Set when the Instantiator drops this node.
            property bool gone: false

            readonly property int size: split.node.sizes[index] ?? 0
            readonly property bool fills: size <= 0
            // Nothing of the node is shown: it takes no room.
            readonly property bool collapsed: modelData.hidden === true
            visible: !collapsed
            // The one child that the SplitView lets fill (a "fill" one, or the
            // last one shown if none is); the "fill" ones of its kind have a
            // share.
            readonly property bool filler: !collapsed && index === split.lastFill
            // A child that is not "fill" shows its size, or its minimum if that
            // is more.
            readonly property real fixedPx: fills || collapsed ? 0 : Math.max(stepped > 0 ? stepped : size, split.horizontal ? minWidth : minHeight)
            onFixedPxChanged: split.recount()
            onMinWidthChanged: split.recount()
            onMinHeightChanged: split.recount()
            onCollapsedChanged: split.recount()

            node: modelData
            view: split.view
            path: split.path.concat([index])

            SplitView.fillWidth: split.node.horizontal && filler
            SplitView.fillHeight: !split.node.horizontal && filler
            // A step of the panel is kept in `stepped`, and goes when the layout
            // brings another node or another size.
            onSizeChanged: stepped = 0
            onNodeChanged: stepped = 0

            readonly property real preferred: filler ? -1 : (fills ? split.fillShares[index] ?? -1 : fixedPx)

            SplitView.preferredWidth: split.node.horizontal ? preferred : -1
            SplitView.preferredHeight: !split.node.horizontal ? preferred : -1
            SplitView.minimumWidth: minWidth
            SplitView.minimumHeight: minHeight
        }
    }
}
