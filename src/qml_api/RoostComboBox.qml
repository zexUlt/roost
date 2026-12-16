import QtQuick
import QtQuick.Controls

// The one drop-down list of the window and the plugins (21-ui.md,
// "Контролы"): 38 high, a hairline of `controlBorder`, the ring of the focus
// outside with a gap of 2 px. The entries of the list are rows of 34 like the
// ones of a session list. The width is the owner's; the height is `minHeight`
// or more (a bar of filters sets 28 and no vertical padding). The name for the
// assistive technology is `label`, else the text that is shown. Disabled:
// `controlBackground`, a frame of `line`, the text in `textMuted`, no opacity.
ComboBox {
    id: control

    // The name of the box for the assistive technology.
    property string label: ""
    // The least height; the text and the paddings may make it more.
    property real minHeight: Roost.theme.fieldHeight

    // The width that shows the widest choice whole: its text, the paddings,
    // and the arrow slot with the gap before it (both are in `rightPadding`;
    // the field of an editable box has paddings of its own). For an owner that sizes
    // the box: `Math.max(number, widestWidth)`.
    readonly property real widestWidth: {
        // Measured again when the model is replaced or a row of it changes in
        // place (the same count, a longer name), not only when the count does.
        void control.model;
        void control.count;
        void control.rowsRevision;
        void metrics.font;
        let widest = 0;
        for (let at = 0; at < control.count; ++at) {
            widest = Math.max(widest, metrics.advanceWidth(control.textAt(at)));
        }
        return Math.ceil(widest) + control.leftPadding + control.rightPadding + control.contentItem.leftPadding + control.contentItem.rightPadding;
    }

    // Counts the changes of the rows of a model object in place (dataChanged),
    // which a reader of `count` does not see; a plain array has no such signal.
    property int rowsRevision: 0

    Connections {
        target: control.model !== null && control.model !== undefined && control.model.dataChanged !== undefined ? control.model : null
        ignoreUnknownSignals: true

        function onDataChanged() {
            control.rowsRevision++;
        }

        function onModelReset() {
            // Later: the delegate model of the box takes the reset after this slot.
            Qt.callLater(() => control.rowsRevision++);
        }
    }

    FontMetrics {
        id: metrics

        font: control.font
    }

    implicitHeight: Math.max(control.minHeight, implicitContentHeight + topPadding + bottomPadding)
    // The arrow, two chevrons of Tabler Icons (icons/outline/selector.svg,
    // THIRD_PARTY_LICENSES) that grow with the font. The slot is 20 wide as in
    // Fusion at the default font and grows with it; the stock `rightPadding`
    // already holds it, so the text is not shortened by it twice.
    indicator: Item {
        x: control.mirrored ? control.padding : control.width - width - control.padding
        y: control.topPadding + (control.availableHeight - height) / 2
        width: Math.round(20 * Roost.theme.fontScale)
        height: Math.round(16 * Roost.theme.fontScale)

        Icon {
            objectName: "comboArrow"
            anchors.centerIn: parent
            size: parent.height
            color: control.enabled ? Roost.theme.textSecondary : Roost.theme.textMuted
            paths: '<path d="M8 9l4 -4l4 4"/><path d="M16 15l-4 4l-4 -4"/>'
        }
    }
    leftPadding: 12
    // As the text field of RoostField: a large font grows the box past 38.
    topPadding: 4
    bottomPadding: 4
    font: Roost.theme.uiFont
    Accessible.name: control.label !== "" ? control.label : control.displayText
    // The whole choice for the assistive technology and, when the box cuts it
    // with an ellipsis, in a tooltip (21-ui.md: nothing is cut for good).
    Accessible.description: control.displayText
    ToolTip.visible: control.hovered && control.contentItem.truncated === true
    ToolTip.delay: 600
    ToolTip.text: control.displayText

    // A closed box shows its choice in this Text. An editable box keeps the
    // stock text field, which the box needs to edit with: it is not replaced.
    Component {
        id: choiceText

        Text {
            leftPadding: 0
            rightPadding: 0
            text: control.displayText
            font: control.font
            color: control.enabled ? Roost.theme.text : Roost.theme.textMuted
            elide: Text.ElideRight
            verticalAlignment: Text.AlignVCenter
        }
    }
    // The disabled text of the stock field of an editable box is muted too.
    Binding {
        target: control.contentItem
        property: "color"
        value: control.enabled ? Roost.theme.text : Roost.theme.textMuted
        when: control.editable
    }
    // contentItem is chosen once, here, by `editable`: switching `editable`
    // at runtime is not supported.
    Component.onCompleted: {
        if (!control.editable) {
            control.contentItem = choiceText.createObject(control);
        }
    }

    delegate: ItemDelegate {
        required property int index

        width: ListView.view ? ListView.view.width : control.width
        implicitHeight: Math.max(Roost.theme.controlHeight, implicitContentHeight + topPadding + bottomPadding)
        leftPadding: 12
        highlighted: control.highlightedIndex === index
        font: Roost.theme.rowFont
        text: control.textAt(index)

        contentItem: Text {
            text: parent.text
            font: parent.font
            elide: Text.ElideRight
            verticalAlignment: Text.AlignVCenter
            color: Roost.theme.text
        }

        background: Rectangle {
            radius: Roost.theme.radiusControl
            color: parent.highlighted ? Roost.theme.hoverBackground : "transparent"
        }
    }

    background: Rectangle {
        radius: Roost.theme.radiusControl
        color: control.enabled ? Roost.theme.inputBackground : Roost.theme.controlBackground
        border.width: 1
        border.color: control.enabled ? Roost.theme.controlBorder : Roost.theme.line

        Rectangle {
            objectName: "comboRing"
            anchors.fill: parent
            anchors.margins: -(2 + Roost.theme.cursorRingWidth)
            visible: control.visualFocus || (control.editable && control.contentItem.activeFocus)
            radius: Roost.theme.radiusControl + 2 + Roost.theme.cursorRingWidth
            color: "transparent"
            border.width: Roost.theme.cursorRingWidth
            border.color: Roost.theme.focus
        }
    }

    popup: Popup {
        y: control.height + 2
        width: control.width
        // Kept inside the window: moved up when it overflows, and not taller
        // than the window.
        margins: 4
        implicitHeight: Math.min(contentItem.implicitHeight + 2 * padding, 300, control.Window.height > 0 ? control.Window.height - 2 * margins : 300)
        padding: 4

        contentItem: ListView {
            clip: true
            implicitHeight: contentHeight
            model: control.popup.visible ? control.delegateModel : null
            currentIndex: control.highlightedIndex
            spacing: Roost.theme.rowGap
        }

        background: Rectangle {
            radius: Roost.theme.radiusControl
            color: Roost.theme.surface
            border.width: 1
            border.color: Roost.theme.line
        }
    }
}
