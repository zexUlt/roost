import QtQuick
import Roost.Api

// A button of a dialog or of a form (design.md §18): RoostButton under the
// flags that the dialogs set. Quiet by default (`normal`), `primary` for the
// accepting one, `destructive` when the action cannot be taken back, `flat`
// (the Button's own) for an action beside a main one: no fill and no frame
// until the mouse is over it (the quiet variant).
RoostButton {
    // The main button of the dialog: the accepting one.
    property bool primary: false
    // The main button of a dialog whose action cannot be taken back: filled
    // with the colour of the error instead of the primary one.
    property bool destructive: false

    boxWhenOff: true
    variant: destructive ? "destructive" : primary ? "primary" : flat ? "quiet" : "normal"
}
