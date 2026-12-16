import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// A titled group of settings (21-ui.md, "Настройки"): the title in `groupFont`,
// an optional line of help under it, and a card with the rows (SettingsRow) one
// under another, a hairline between them. Built-in pages and the pages of
// plugins are made of these groups. Whatever is put inside goes into the card.
ColumnLayout {
    id: group

    property string title: ""
    property string help: ""
    default property alias rows: card.data
    readonly property alias titleLabel: heading
    readonly property alias helpLabel: helpText
    readonly property alias card: frame
    // The least width of the card: its widest row. A page declares the widest
    // of its groups as its own (`Layout.minimumWidth`), so that the window does
    // not go narrower than the rows.
    readonly property real leastWidth: frame.Layout.minimumWidth
    // Where the card starts, from the top of the group: the heading and the
    // help over it with the gaps. Not read from the layout, so it holds for a
    // group that is not shown.
    // With a query typed, the group shows only if a row of it is found; a group
    // of no setting shows nothing then.
    readonly property bool shown: {
        if (!(Window.window?.searching ?? false)) {
            return true;
        }
        if (!visible) {
            return false;
        }
        for (const row of card.children) {
            if (row.isSettingsRow === true && row.found) {
                return true;
            }
        }
        return false;
    }
    readonly property real cardTop: (title !== "" ? heading.implicitHeight + spacing : 0) + (help !== "" ? helpText.implicitHeight + spacing : 0)

    Layout.fillWidth: true
    Layout.topMargin: shown ? 8 : 0
    // Not shown, it takes no room: said to the layout of the page, which does
    // not hear that the group inside it has nothing to show.
    Layout.preferredHeight: shown ? -1 : 0
    Layout.maximumHeight: shown ? Number.POSITIVE_INFINITY : 0
    spacing: 8

    Label {
        id: heading

        Layout.fillWidth: true
        visible: group.title !== "" && group.shown
        elide: Text.ElideRight
        color: Roost.theme.text
        font: Roost.theme.groupFont
        text: group.title
        Accessible.role: Accessible.Heading
        Accessible.name: text
    }

    Label {
        id: helpText

        // At most 80 characters wide (21-ui.md, "Шрифт").
        Layout.fillWidth: true
        Layout.maximumWidth: Math.ceil(80 * helpMetrics.averageCharacterWidth)
        visible: text !== "" && group.shown
        wrapMode: Text.Wrap
        color: Roost.theme.textMuted
        font: Roost.theme.metaFont
        text: group.help
    }

    FontMetrics {
        id: helpMetrics

        font: Roost.theme.metaFont
    }

    Rectangle {
        id: frame

        // Collapsed by the size, not by `visible`: the rows are in it, and a row
        // that reads `visible` as "hidden by its author" (SettingsRow.found)
        // would never be found again, the group never shown.
        clip: !group.shown
        Layout.fillWidth: true
        Layout.maximumHeight: group.shown ? Number.POSITIVE_INFINITY : 0
        implicitHeight: card.implicitHeight + 2
        // The card is no layout item of its own: the least width of the group
        // is the widest least width of its rows, else a narrow window clips them.
        Layout.minimumWidth: {
            if (!group.shown) {
                return 0;
            }
            let least = 0;
            for (const row of card.children) {
                if (row.visible && row.leastWidth !== undefined) {
                    least = Math.max(least, row.leastWidth);
                }
            }
            return least + 2;
        }
        radius: Roost.theme.radiusCard
        color: Roost.theme.surface
        border.width: 1
        border.color: Roost.theme.line

        ColumnLayout {
            id: card

            // Whether a row of the card must go narrow: all rows then do.
            readonly property bool groupNarrow: {
                for (const row of card.children) {
                    if (row.visible && row.wantsNarrow === true) {
                        return true;
                    }
                }
                return false;
            }

            anchors.fill: parent
            anchors.margins: 1
            spacing: 0
        }
    }
}
