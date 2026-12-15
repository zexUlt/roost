import QtQuick
import QtQuick.Controls

// The one drop-down list of the window and the plugins (21-ui.md,
// "Контролы"): 38 high, a hairline of `controlBorder`, the ring of the focus
// outside with a gap of 2 px. The entries of the list are rows of 34 like the
// ones of a session list. The width is the owner's; the height is `minHeight`
// or more (a bar of filters sets 28 and no vertical padding). The name for the
// assistive technology is `label`, else the text that is shown.
ComboBox {
    id: control

    // The name of the box for the assistive technology.
    property string label: ""
    // The least height; the text and the paddings may make it more.
    property real minHeight: 38

    implicitHeight: Math.max(control.minHeight, implicitContentHeight + topPadding + bottomPadding)
    leftPadding: 12
    font: Roost.theme.uiFont
    Accessible.name: control.label !== "" ? control.label : control.displayText

    delegate: ItemDelegate {
        required property int index

        width: ListView.view ? ListView.view.width : control.width
        implicitHeight: Math.max(34, implicitContentHeight + topPadding + bottomPadding)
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
        color: Roost.theme.inputBackground
        border.width: 1
        border.color: Roost.theme.controlBorder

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
        implicitHeight: Math.min(contentItem.implicitHeight + 2 * padding, 300)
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
