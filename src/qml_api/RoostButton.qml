import QtQuick
import QtQuick.Controls

// The one button of the window (21-ui.md, "Контролы"): the shell and the
// plugins do not keep a copy of it. `variant` is its look:
//   "normal"  surface and a `line` border (the default),
//   "primary" the accepting one, one per dialog, card or row of actions,
//   "destructive" the accepting one of an action that cannot be taken back,
//             filled with the error colour instead of the primary one,
//   "quiet"   no fill and no border until the mouse is over it,
//   "link"    text only, with the ring of the focus around it; the hand is
//             over a link and only over a link, over any other button it is
//             the arrow (a MouseArea with a `cursorShape` has no place here).
// The name of the button for the assistive technology is its `text`; a button
// with no text (RoostIconButton) is named by `tip`, which is also its tooltip
// (after 600 ms) with the key of its command, `key`, when it has one. Return
// and Enter press it, as Space does. A press by the assistive technology
// (`Accessible.onPressAction`) is a click.
//
// The height is `minHeight` or more, as the text and the paddings ask: the
// control that makes the height follow the font changes `minHeight`, not this
// file's layout.
Button {
    id: control

    property string variant: "normal"
    // What the tooltip says, and the name of a button with no text.
    property string tip: ""
    // The key of the command of the button, "" if it has none.
    property string key: ""
    // The least height; the paddings and the text may make it more.
    property real minHeight: control.variant === "link" ? Roost.theme.iconButtonSize : Roost.theme.controlHeight
    // The least width of the frame; the text and the paddings may make it more.
    property real minWidth: control.isLink ? 0 : 64
    // A quiet button that is off keeps its plate and its frame (FormButton's
    // `flat` did).
    property bool boxWhenOff: false
    // A round button (the send button of the chat): the radius is half the
    // height. Meant for a square one, as RoostIconButton.
    property bool round: false
    // The frame of a button that has one (`normal`, a plate that is off).
    property color frameColor: Roost.theme.line

    // Not `primary`, `destructive` or `link`: FormButton keeps those names as
    // its own flags.
    readonly property bool isPrimary: control.variant === "primary"
    readonly property bool isDestructive: control.variant === "destructive"
    readonly property bool isLink: control.variant === "link"
    readonly property bool isPlain: control.variant === "quiet" || control.isLink

    implicitHeight: Math.max(control.minHeight, implicitContentHeight + topPadding + bottomPadding)
    leftPadding: control.isLink ? 4 : 12
    rightPadding: control.isLink ? 4 : 12
    font: Roost.theme.rowFont
    Accessible.role: Accessible.Button
    Accessible.name: control.text !== "" ? control.text : control.tip
    Accessible.onPressAction: control.click()
    ToolTip.visible: control.hovered && ToolTip.text !== ""
    ToolTip.delay: 600
    ToolTip.text: control.key !== "" && control.tip !== "" ? control.tip + " · " + control.key : control.tip

    // A held key clicks once.
    Keys.onReturnPressed: event => {
        if (control.enabled && control.visible && !event.isAutoRepeat) {
            control.click();
        }
    }
    Keys.onEnterPressed: event => {
        if (control.enabled && control.visible && !event.isAutoRepeat) {
            control.click();
        }
    }

    // The hand is for the link.
    HoverHandler {
        enabled: control.isLink
        cursorShape: Qt.PointingHandCursor
    }

    contentItem: Text {
        text: control.text
        font: control.font
        elide: control.isLink ? Text.ElideNone : Text.ElideRight
        horizontalAlignment: control.isLink ? Text.AlignLeft : Text.AlignHCenter
        verticalAlignment: Text.AlignVCenter
        color: !control.enabled ? Roost.theme.textMuted : control.isPrimary || control.isDestructive ? Roost.theme.primaryText : control.hovered ? Roost.theme.text : Roost.theme.textSecondary
    }

    background: Rectangle {
        implicitWidth: control.minWidth
        radius: control.round ? height / 2 : control.isLink ? Roost.theme.radiusSmall : Roost.theme.radiusControl
        color: control.isLink ? "transparent" : !control.enabled ? (control.isPlain && !control.boxWhenOff ? "transparent" : Roost.theme.controlBackground) : control.isDestructive ? (control.down ? Roost.theme.errorPressed : control.hovered ? Roost.theme.errorHover : Roost.theme.error) : control.isPrimary ? (control.down ? Roost.theme.primaryPressed : control.hovered ? Roost.theme.primaryHover : Roost.theme.primary) : (control.down ? Roost.theme.pressedBackground : control.hovered ? Roost.theme.hoverBackground : control.isPlain ? "transparent" : Roost.theme.surface)
        border.width: control.isPlain && (control.enabled || !control.boxWhenOff) ? 0 : 1
        border.color: (control.isPrimary || control.isDestructive) && control.enabled ? color : control.frameColor

        // The ring of the focus, outside with a gap of 2 px.
        Rectangle {
            objectName: "focusRing"
            anchors.fill: parent
            anchors.margins: -(2 + Roost.theme.cursorRingWidth)
            visible: control.visualFocus
            radius: parent.radius + 2 + Roost.theme.cursorRingWidth
            color: "transparent"
            border.width: Roost.theme.cursorRingWidth
            border.color: Roost.theme.focus
        }
    }
}
