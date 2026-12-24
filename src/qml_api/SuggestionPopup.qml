import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// A list of suggested strings under a text field, for the field that owns it
// (the directory of a new session, the slash commands of the chat). It never
// takes the focus: the keys stay in the field, whose handler moves
// `currentIndex` with Up and Down and calls `pick()` on Tab or Enter. The
// owner shows and hides it with `visible` and sets `parent` to the field; the
// list is `width` wide under the parent, 8 rows at most before it scrolls and
// keeps the chosen row in view. A click on a row also picks it. A row is a
// string, or an object whose `textRole` field is the string to pick and whose
// `detailRole` field is a muted one-line description after it. Looks as the
// popup of RoostComboBox.
Popup {
    id: control

    // The rows to show, a plain list of strings or of objects (see above).
    property var model: []
    // The field of an object row that is the string; "" when rows are strings.
    property string textRole: ""
    // The field of an object row that is the description; "" for none.
    property string detailRole: ""
    // Shown before each string; picking still gives the string alone.
    property string namePrefix: ""
    // The highlighted row, -1 for none.
    property int currentIndex: -1
    // New rows keep the highlighted string, if they have it: for rows that
    // change while the text of the field does not. The owner sets
    // `currentIndex` to -1 when the text changes.
    property bool keepsChosen: false
    // The highlighted string, "" for none.
    property string chosen: ""

    // The string of the row that was picked.
    signal picked(string text)

    // With descriptions the names have one width, the widest of the rows (at
    // most half of the list), so that the descriptions start at one x.
    readonly property real nameWidth: {
        if (control.detailRole === "") {
            return 0;
        }
        let widest = 0;
        for (const entry of control.model) {
            widest = Math.max(widest, metrics.advanceWidth(control.namePrefix + control.textOf(entry)));
        }
        return Math.min(Math.ceil(widest), Math.round(control.availableWidth / 2));
    }

    FontMetrics {
        id: metrics

        font: Roost.theme.rowFont
    }

    function textOf(entry) {
        return control.textRole === "" ? entry : entry[control.textRole];
    }

    function detailOf(entry) {
        return control.detailRole === "" ? "" : (entry[control.detailRole] ?? "");
    }

    // Picks the highlighted row; nothing when there is none.
    function pick() {
        if (control.currentIndex >= 0 && control.currentIndex < control.model.length) {
            control.picked(control.textOf(control.model[control.currentIndex]));
        }
    }

    // Moves the highlighted row: Down (step > 0) to the next one, at the end
    // it stays; Up (step < 0) to the previous one, from the first row back to
    // none (-1), from none to the last row.
    function move(step) {
        const last = control.model.length - 1;
        if (step > 0) {
            control.currentIndex = Math.min(control.currentIndex + 1, last);
        } else {
            control.currentIndex = control.currentIndex < 0 ? last : control.currentIndex - 1;
        }
    }

    // Keeps the list inside the window: under the field, or above it when
    // there is more room there; the height is cut to the room that is left.
    function place() {
        if (!parent || !parent.Window.window) {
            return;
        }
        const top = parent.mapToItem(null, 0, 0).y;
        const below = parent.Window.height - top - parent.height - 2 - margins;
        const above = top - 2 - margins;
        const want = Math.min(contentItem.contentHeight, 8 * (Roost.theme.controlHeight + Roost.theme.rowGap)) + 2 * padding;
        const up = want > below && above > below;
        height = Math.max(0, Math.min(want, up ? above : below));
        y = up ? -height - 2 : parent.height + 2;
    }

    y: (parent ? parent.height : 0) + 2
    width: parent ? parent.width : 200
    margins: 4
    padding: 4
    focus: false
    onAboutToShow: place()
    onCurrentIndexChanged: chosen = currentIndex >= 0 && currentIndex < model.length ? textOf(model[currentIndex]) : ""
    // New rows start with none chosen.
    onModelChanged: currentIndex = keepsChosen && chosen !== "" ? model.findIndex(entry => textOf(entry) === chosen) : -1
    closePolicy: Popup.NoAutoClose

    contentItem: ListView {
        objectName: "suggestionList"
        clip: true
        implicitHeight: Math.min(contentHeight, 8 * (Roost.theme.controlHeight + Roost.theme.rowGap))
        model: control.visible ? control.model : null
        currentIndex: control.currentIndex
        spacing: Roost.theme.rowGap
        interactive: false
        onContentHeightChanged: control.place()

        // The list follows the window when it shrinks and the field when the
        // form scrolls (the popup item is moved by the field's ancestors).
        Connections {
            target: control.parent ? control.parent.Window.window : null
            function onHeightChanged() {
                if (control.visible) {
                    control.place();
                }
            }
        }
        Connections {
            target: control.contentItem.parent
            function onYChanged() {
                if (control.visible) {
                    control.place();
                }
            }
        }
        onCurrentIndexChanged: if (currentIndex >= 0)
            positionViewAtIndex(currentIndex, ListView.Contain)

        delegate: Rectangle {
            id: row

            required property var modelData
            required property int index
            readonly property string name: control.textOf(modelData)
            readonly property string detail: control.detailOf(modelData)

            width: ListView.view.width
            height: Roost.theme.controlHeight
            radius: Roost.theme.radiusControl
            color: index === control.currentIndex ? Roost.theme.selectedBackground : "transparent"

            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 12
                anchors.rightMargin: 12
                spacing: 12

                Text {
                    objectName: "suggestionName"
                    Layout.fillWidth: row.detail === ""
                    Layout.preferredWidth: row.detail === "" ? -1 : control.nameWidth
                    Layout.fillHeight: true
                    text: control.namePrefix + row.name
                    textFormat: Text.PlainText
                    font: Roost.theme.rowFont
                    color: Roost.theme.text
                    elide: Text.ElideMiddle
                    verticalAlignment: Text.AlignVCenter
                }

                Text {
                    objectName: "suggestionDetail"
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    visible: row.detail !== ""
                    text: row.detail
                    textFormat: Text.PlainText
                    font: Roost.theme.rowFont
                    color: Roost.theme.textSecondary
                    elide: Text.ElideRight
                    maximumLineCount: 1
                    verticalAlignment: Text.AlignVCenter
                }
            }

            MouseArea {
                anchors.fill: parent
                onClicked: control.picked(row.name)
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
