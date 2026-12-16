import QtQuick
import QtQuick.Controls

// A list of suggested strings under a text field, for the field that owns it
// (the directory of a new session, later the slash commands of the chat). It
// never takes the focus: the keys stay in the field, whose handler moves
// `currentIndex` with Up and Down and calls `pick()` on Tab or Enter. The
// owner shows and hides it with `visible` and sets `parent` to the field; the
// list is `width` wide under the parent, 8 rows at most before it scrolls.
// A click on a row also picks it. Looks as the popup of RoostComboBox.
Popup {
    id: control

    // The strings to show, a plain list.
    property var model: []
    // The highlighted row, -1 for none.
    property int currentIndex: -1

    // The string of the row that was picked.
    signal picked(string text)

    // Picks the highlighted row; nothing when there is none.
    function pick() {
        if (control.currentIndex >= 0 && control.currentIndex < control.model.length) {
            control.picked(control.model[control.currentIndex]);
        }
    }

    y: (parent ? parent.height : 0) + 2
    width: parent ? parent.width : 200
    margins: 4
    padding: 4
    focus: false
    closePolicy: Popup.NoAutoClose

    contentItem: ListView {
        objectName: "suggestionList"
        clip: true
        implicitHeight: Math.min(contentHeight, 8 * (Roost.theme.controlHeight + Roost.theme.rowGap))
        model: control.visible ? control.model : null
        currentIndex: control.currentIndex
        spacing: Roost.theme.rowGap
        interactive: false

        delegate: Rectangle {
            required property string modelData
            required property int index

            width: ListView.view.width
            height: Roost.theme.controlHeight
            radius: Roost.theme.radiusControl
            color: index === control.currentIndex ? Roost.theme.hoverBackground : "transparent"

            Text {
                anchors.fill: parent
                anchors.leftMargin: 12
                anchors.rightMargin: 12
                text: parent.modelData
                textFormat: Text.PlainText
                font: Roost.theme.rowFont
                color: Roost.theme.text
                elide: Text.ElideMiddle
                verticalAlignment: Text.AlignVCenter
            }

            MouseArea {
                anchors.fill: parent
                onClicked: control.picked(parent.modelData)
            }
        }
    }

    background: Rectangle {
        radius: Roost.theme.radiusControl
        color: Roost.theme.surface
        border.width: 1
        border.color: Roost.theme.line
    }
}
