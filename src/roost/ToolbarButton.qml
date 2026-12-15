import QtQuick
import QtQuick.Controls
import Roost.Api

// A button of the toolbar (Linux only: macOS has the native menu bar): a quiet
// RoostButton (design.md §18). `key` is the key of the command of the button in
// the window's keymap table, "" if it has none on this platform; the tooltip
// shows it alone, the button has its words (design.md §19, "Где искать
// команду").
RoostButton {
    variant: "quiet"
    minWidth: 34
    ToolTip.text: key
}
