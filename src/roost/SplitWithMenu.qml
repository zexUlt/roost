import QtQuick
import QtQuick.Controls
import QtQml.Models
import Roost.Api

// The menu "Split with…" (design.md §6): two items per panel type, to the right
// of the panel or below it. It edits nothing: an item is `picked`, and the owner
// (the panel menu, or the menu under the Split button of a header) asks the
// layout view for the edit on its panel.
RoostMenu {
    id: root

    // The panel types that it offers: ids.
    property var panelTypes: []
    // Their names, id -> the `title` of the panel in its manifest: what the
    // rows show; the id of a panel without one.
    property var panelTitles: ({})
    // Those of them that belong to an experimental plugin.
    property var experimentalPanelTypes: []
    // The start of the objectName of an item; the two menus of a window have
    // each its own, so that a test finds the item of the menu it looks at.
    property string itemPrefix: "menuSplitWith_"

    // The user chose `action` (splitRight, splitDown) with the panel `type`.
    signal picked(string action, string type)

    title: "Split with…"

    Instantiator {
        model: root.panelTypes.length * 2

        delegate: MenuRow {
            required property int index

            readonly property string type: root.panelTypes[Math.floor(index / 2)]
            readonly property bool toRight: index % 2 === 0

            objectName: root.itemPrefix + type + (toRight ? "_right" : "_down")
            text: (toRight ? "Right: " : "Down: ") + String(root.panelTitles[type] || type).replace(/[\u0000-\u001f\u007f-\u009f\u2028\u2029]/g, " ")
            note: root.experimentalPanelTypes.includes(type) ? "experimental" : ""
            onTriggered: root.picked(toRight ? "splitRight" : "splitDown", type)
        }
        onObjectAdded: (index, object) => root.insertItem(index, object)
        onObjectRemoved: (index, object) => root.removeItem(object)
    }
}
