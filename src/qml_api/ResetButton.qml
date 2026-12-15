import QtQuick

// The reset of one setting (21-ui.md, "Настройки"): a RoostIconButton with the
// Tabler arrow-back-up and a tip, in the fixed place of a SettingsRow. It hides
// when the setting is back at its default, and a hidden item drops the keyboard
// to the window: when the button has the keyboard (a key, or a click where a
// press gives the focus), `returnTo`, the control of its row, takes it first
// (`released` comes before `clicked`) and `focusReturned` says so. A click that
// left the keyboard elsewhere leaves it there.
RoostIconButton {
    id: button

    property Item returnTo: null

    signal focusReturned

    paths: '<path d="M9 14l-4 -4l4 -4" /><path d="M5 10h11a4 4 0 1 1 0 8h-1" />'
    tip: "Reset to default"
    variant: "normal"
    onReleased: {
        if (activeFocus && returnTo !== null) {
            returnTo.forceActiveFocus(Qt.TabFocusReason);
            focusReturned();
        }
    }
}
